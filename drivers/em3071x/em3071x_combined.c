// SPDX-License-Identifier: GPL-2.0

#include <linux/compat.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <linux/sensor-dev.h>

#define EM3071X_REG_CONTROL		0x01
#define EM3071X_REG_INTERRUPT		0x02
#define EM3071X_REG_PS_LOW		0x03
#define EM3071X_REG_PS_HIGH		0x04
#define EM3071X_REG_ALS_LOW		0x05
#define EM3071X_REG_ALS_MID		0x06
#define EM3071X_REG_ALS_HIGH		0x07
#define EM3071X_REG_PS_DATA		0x08
#define EM3071X_REG_ALS_DATA_LOW	0x09
#define EM3071X_REG_ALS_DATA_HIGH	0x0a
#define EM3071X_REG_RESET		0x0e
#define EM3071X_REG_PS_OFFSET		0x0f
#define EM3071X_REG_ID			0x00

#define EM3071X_ID			0x31
#define EM3071X_ALS_ENABLE		0x06
#define EM3071X_ALS_ENABLE_MASK		0x06
#define EM3071X_PS_ENABLE		0x80
#define EM3071X_PS_CONFIG_MASK		0xf8
#define EM3071X_PS_LED_SHIFT		3
#define EM3071X_PS_OFFSET_SHIFT		1
#define EM3071X_PS_OFFSET_MAX		0x0fU

#define EM3071X_DEFAULT_POLL_MS		100
#define EM3071X_DEFAULT_PS_LOW		0x40
#define EM3071X_DEFAULT_PS_HIGH		0x48
#define EM3071X_DEFAULT_PS_OFFSET	0x00
#define EM3071X_DEFAULT_PS_POWER	0x05

/*
 * EM30718/19 example: registers 0x03/0x04 hold 8-bit PS thresholds.
 * This driver also uses them to map polled counts, not as interrupt hysteresis.
 * The example's 8-count gap is smaller than the recommended 10-count gap.
 * Register 0x0f bits 4:1 control offset; 0 means no crosstalk compensation.
 * Register 0x01 bits 5:3 select LED drive; 7 is listed as 200 mA (TBD),
 * not a verified current or safe limit for the installed sensor and board.
 */
#define EM3071X_EXAMPLE_PS_POWER	0x07

static bool datasheet_init = true;
module_param(datasheet_init, bool, 0444);
MODULE_PARM_DESC(datasheet_init, "Use datasheet initialization order (default on)");

static bool datasheet_ps_example;
module_param(datasheet_ps_example, bool, 0444);
MODULE_PARM_DESC(datasheet_ps_example,
		 "Use experimental PS example LED setting 7 (nominal 200mA TBD)");

static bool ps_example_led5;
module_param(ps_example_led5, bool, 0444);
MODULE_PARM_DESC(ps_example_led5,
		 "Use existing LED setting 5 with datasheet_ps_example");

struct em3071x_data;

struct em3071x_misc {
	struct miscdevice miscdev;
	struct em3071x_data *data;
	bool proximity;
	bool registered;
};

struct em3071x_data {
	struct i2c_client *client;
	struct kref refcount;
	struct mutex lock;
	struct mutex control_lock;
	struct delayed_work als_work;
	struct delayed_work ps_work;
	struct input_dev *als_input;
	struct input_dev *ps_input;
	struct em3071x_misc als_misc;
	struct em3071x_misc ps_misc;
	unsigned int poll_ms;
	u8 ps_threshold_low;
	u8 ps_threshold_high;
	u8 ps_offset;
	u8 ps_power;
	int last_als;
	int last_ps;
	int last_als_raw;
	int last_ps_raw;
	bool als_enabled;
	bool ps_enabled;
	bool als_last_valid;
	bool ps_last_valid;
	bool suspended;
	bool removed;
};

static void em3071x_free(struct kref *refcount)
{
	struct em3071x_data *data =
		container_of(refcount, struct em3071x_data, refcount);

	kfree(data);
}

static int em3071x_read_reg(struct i2c_client *client, u8 reg, u8 *value)
{
	struct i2c_msg messages[2];
	u8 address = reg;
	u8 result;
	int ret;

	messages[0].addr = client->addr;
	messages[0].flags = 0;
	messages[0].len = sizeof(address);
	messages[0].buf = &address;
	messages[1].addr = client->addr;
	messages[1].flags = I2C_M_RD;
	messages[1].len = sizeof(result);
	messages[1].buf = &result;

	ret = i2c_transfer(client->adapter, messages, ARRAY_SIZE(messages));
	if (ret < 0)
		return ret;
	if (ret != ARRAY_SIZE(messages))
		return -EIO;

	*value = result;
	return 0;
}

static int em3071x_write_reg(struct i2c_client *client, u8 reg, u8 value)
{
	u8 buffer[] = { reg, value };
	int ret;

	ret = i2c_master_send(client, buffer, sizeof(buffer));
	if (ret < 0)
		return ret;
	if (ret != sizeof(buffer))
		return -EIO;

	return 0;
}

static int em3071x_update_als(struct em3071x_data *data, bool enable)
{
	u8 control;
	int ret;

	ret = em3071x_read_reg(data->client, EM3071X_REG_CONTROL, &control);
	if (ret)
		return ret;

	control &= ~EM3071X_ALS_ENABLE_MASK;
	if (enable)
		control |= EM3071X_ALS_ENABLE;

	return em3071x_write_reg(data->client, EM3071X_REG_CONTROL, control);
}

static int em3071x_update_ps(struct em3071x_data *data, bool enable)
{
	u8 control;
	int ret;

	ret = em3071x_read_reg(data->client, EM3071X_REG_CONTROL, &control);
	if (ret)
		return ret;

	if (enable) {
		control &= ~EM3071X_PS_CONFIG_MASK;
		control |= EM3071X_PS_ENABLE |
			   (data->ps_power << EM3071X_PS_LED_SHIFT);
	} else {
		control &= ~EM3071X_PS_ENABLE;
	}

	return em3071x_write_reg(data->client, EM3071X_REG_CONTROL, control);
}

static int em3071x_configure_registers(struct em3071x_data *data)
{
	int ret;

	if (datasheet_init) {
		ret = em3071x_write_reg(data->client, EM3071X_REG_CONTROL, 0x00);
		if (ret)
			return ret;
		ret = em3071x_write_reg(data->client, EM3071X_REG_INTERRUPT, 0x00);
		if (ret)
			return ret;
		ret = em3071x_write_reg(data->client, EM3071X_REG_RESET, 0x00);
		if (ret)
			return ret;
	}

	ret = em3071x_write_reg(data->client, EM3071X_REG_PS_LOW,
				data->ps_threshold_low);
	if (ret)
		return ret;

	ret = em3071x_write_reg(data->client, EM3071X_REG_PS_HIGH,
				data->ps_threshold_high);
	if (ret)
		return ret;

	ret = em3071x_write_reg(data->client, EM3071X_REG_PS_OFFSET,
				data->ps_offset << EM3071X_PS_OFFSET_SHIFT);
	if (ret)
		return ret;

	ret = em3071x_write_reg(data->client, EM3071X_REG_ALS_LOW, 0x00);
	if (ret)
		return ret;

	ret = em3071x_write_reg(data->client, EM3071X_REG_ALS_MID, 0xf0);
	if (ret)
		return ret;

	return em3071x_write_reg(data->client, EM3071X_REG_ALS_HIGH, 0xff);
}

static int em3071x_read_als_index(struct em3071x_data *data, int *index,
				  int *raw_value)
{
	u8 low;
	u8 high;
	int raw;
	int ret;

	ret = em3071x_read_reg(data->client, EM3071X_REG_ALS_DATA_LOW, &low);
	if (ret)
		return ret;
	ret = em3071x_read_reg(data->client, EM3071X_REG_ALS_DATA_HIGH, &high);
	if (ret)
		return ret;

	raw = ((high & 0x0f) << 8) | low;
	*raw_value = raw;
	if (raw <= 10)
		*index = 0;
	else if (raw <= 60)
		*index = 1;
	else if (raw <= 122)
		*index = 2;
	else if (raw <= 200)
		*index = 3;
	else if (raw <= 400)
		*index = 4;
	else if (raw <= 800)
		*index = 5;
	else if (raw <= 1260)
		*index = 6;
	else
		*index = 7;

	return 0;
}

static int em3071x_read_ps_value(struct em3071x_data *data, int *value,
				 int *raw_value)
{
	u8 raw;
	int ret;

	ret = em3071x_read_reg(data->client, EM3071X_REG_PS_DATA, &raw);
	if (ret)
		return ret;

	*raw_value = raw;
	if (raw >= data->ps_threshold_high)
		*value = 0;
	else if (raw <= data->ps_threshold_low)
		*value = 255;
	else
		*value = 255 - raw;

	return 0;
}

static int em3071x_report_als_locked(struct em3071x_data *data)
{
	int index;
	int raw;
	int ret;

	ret = em3071x_read_als_index(data, &index, &raw);
	if (ret)
		return ret;

	data->last_als_raw = raw;
	if (!data->als_last_valid || data->last_als != index) {
		input_report_abs(data->als_input, ABS_MISC, index);
		input_sync(data->als_input);
		data->last_als = index;
		data->als_last_valid = true;
	}

	return 0;
}

static int em3071x_report_ps_locked(struct em3071x_data *data)
{
	int value;
	int raw;
	int ret;

	ret = em3071x_read_ps_value(data, &value, &raw);
	if (ret)
		return ret;

	data->last_ps_raw = raw;
	if (!data->ps_last_valid || data->last_ps != value) {
		input_report_abs(data->ps_input, ABS_DISTANCE, value);
		input_sync(data->ps_input);
		data->last_ps = value;
		data->ps_last_valid = true;
	}

	return 0;
}

static ssize_t em3071x_raw_show(struct device *dev, char *buf, bool proximity)
{
	struct em3071x_data *data = dev_get_drvdata(dev);
	bool enabled, valid;
	int value;
	int ret = 0;

	mutex_lock(&data->lock);
	enabled = proximity ? data->ps_enabled : data->als_enabled;
	valid = proximity ? data->ps_last_valid : data->als_last_valid;
	if (data->removed)
		ret = -ENODEV;
	else if (!enabled || data->suspended || !valid)
		ret = -ENODATA;
	else
		value = proximity ? data->last_ps_raw : data->last_als_raw;
	mutex_unlock(&data->lock);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%d\n", value);
}

static ssize_t als_raw_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	return em3071x_raw_show(dev, buf, false);
}
static DEVICE_ATTR_RO(als_raw);

static ssize_t ps_raw_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	return em3071x_raw_show(dev, buf, true);
}
static DEVICE_ATTR_RO(ps_raw);

static struct attribute *em3071x_raw_attrs[] = {
	&dev_attr_als_raw.attr,
	&dev_attr_ps_raw.attr,
	NULL,
};

static const struct attribute_group em3071x_raw_group = {
	.attrs = em3071x_raw_attrs,
};

static void em3071x_poll(struct em3071x_data *data, bool proximity)
{
	struct delayed_work *work = proximity ? &data->ps_work : &data->als_work;
	bool enabled;
	unsigned int delay;
	int ret;

	mutex_lock(&data->lock);
	enabled = proximity ? data->ps_enabled : data->als_enabled;
	if (enabled && !data->suspended) {
		ret = proximity ? em3071x_report_ps_locked(data) :
				  em3071x_report_als_locked(data);
		if (ret) {
			if (proximity)
				data->ps_last_valid = false;
			else
				data->als_last_valid = false;
			dev_err_ratelimited(&data->client->dev,
					    "%s: sample read failed: %d\n",
					    proximity ? "PS" : "ALS", ret);
		}
	}
	enabled = enabled && !data->suspended;
	delay = data->poll_ms;
	mutex_unlock(&data->lock);

	if (enabled)
		schedule_delayed_work(work, msecs_to_jiffies(delay));
}

static void em3071x_als_work(struct work_struct *work)
{
	struct em3071x_data *data =
		container_of(to_delayed_work(work), struct em3071x_data, als_work);

	em3071x_poll(data, false);
}

static void em3071x_ps_work(struct work_struct *work)
{
	struct em3071x_data *data =
		container_of(to_delayed_work(work), struct em3071x_data, ps_work);

	em3071x_poll(data, true);
}

static int em3071x_set_enabled(struct em3071x_data *data, bool proximity,
			       bool enable)
{
	struct delayed_work *work = proximity ? &data->ps_work : &data->als_work;
	bool *enabled = proximity ? &data->ps_enabled : &data->als_enabled;
	int rollback_ret;
	int ret = 0;

	mutex_lock(&data->control_lock);
	mutex_lock(&data->lock);

	if (data->removed) {
		mutex_unlock(&data->lock);
		mutex_unlock(&data->control_lock);
		return -ENODEV;
	}

	if (*enabled == enable)
		goto out_unlock;

	if (!data->suspended) {
		ret = proximity ? em3071x_update_ps(data, enable) :
				  em3071x_update_als(data, enable);
		if (ret)
			goto out_unlock;
	}

	*enabled = enable;
	if (proximity)
		data->ps_last_valid = false;
	else
		data->als_last_valid = false;

	if (enable && !data->suspended) {
		ret = proximity ? em3071x_report_ps_locked(data) :
				  em3071x_report_als_locked(data);
		if (ret) {
			*enabled = false;
			rollback_ret = proximity ? em3071x_update_ps(data, false) :
						   em3071x_update_als(data, false);
			if (rollback_ret)
				dev_err(&data->client->dev,
					"failed to roll back sensor enable: %d\n",
					rollback_ret);
			goto out_unlock;
		}
	}

out_unlock:
	enable = *enabled && !data->suspended;
	mutex_unlock(&data->lock);

	if (!enable)
		cancel_delayed_work_sync(work);
	else
		schedule_delayed_work(work, 0);

	mutex_unlock(&data->control_lock);
	return ret;
}

static int em3071x_set_poll_rate(struct em3071x_data *data, unsigned int delay)
{
	bool enabled;

	if (delay < 5)
		delay = 5;
	else if (delay > 200)
		delay = 200;

	mutex_lock(&data->control_lock);
	mutex_lock(&data->lock);
	if (data->removed) {
		mutex_unlock(&data->lock);
		mutex_unlock(&data->control_lock);
		return -ENODEV;
	}
	data->poll_ms = delay;
	enabled = data->als_enabled && !data->suspended;
	mutex_unlock(&data->lock);

	cancel_delayed_work_sync(&data->als_work);
	if (enabled)
		schedule_delayed_work(&data->als_work, msecs_to_jiffies(delay));

	mutex_unlock(&data->control_lock);
	return 0;
}

static int em3071x_open(struct inode *inode, struct file *file)
{
	struct em3071x_misc *misc =
		container_of((struct miscdevice *)file->private_data,
			     struct em3071x_misc, miscdev);
	struct em3071x_data *data = misc->data;
	int ret = 0;

	/* misc_open serializes this callback against misc_deregister. */
	mutex_lock(&data->lock);
	if (data->removed)
		ret = -ENODEV;
	else
		kref_get(&data->refcount);
	mutex_unlock(&data->lock);

	return ret;
}

static int em3071x_release(struct inode *inode, struct file *file)
{
	struct em3071x_misc *misc =
		container_of((struct miscdevice *)file->private_data,
			     struct em3071x_misc, miscdev);

	kref_put(&misc->data->refcount, em3071x_free);
	return 0;
}

static long em3071x_ioctl(struct file *file, unsigned int command,
			  unsigned long argument)
{
	struct em3071x_misc *misc =
		container_of((struct miscdevice *)file->private_data,
			     struct em3071x_misc, miscdev);
	struct em3071x_data *data = misc->data;
	void __user *argp = (void __user *)argument;
	int enabled;
	short delay;
	int ret;

	switch (command) {
	case LIGHTSENSOR_IOCTL_GET_ENABLED:
	case PSENSOR_IOCTL_GET_ENABLED:
		mutex_lock(&data->lock);
		if (data->removed) {
			mutex_unlock(&data->lock);
			return -ENODEV;
		}
		enabled = misc->proximity ? data->ps_enabled : data->als_enabled;
		mutex_unlock(&data->lock);
		return copy_to_user(argp, &enabled, sizeof(enabled)) ? -EFAULT : 0;

	case LIGHTSENSOR_IOCTL_ENABLE:
	case PSENSOR_IOCTL_ENABLE:
	case PSENSOR_IOCTL_DISABLE:
		if (copy_from_user(&enabled, argp, sizeof(enabled)))
			return -EFAULT;
		if (enabled != 0 && enabled != 1)
			return -EINVAL;
		if (command == PSENSOR_IOCTL_DISABLE)
			enabled = 0;
		return em3071x_set_enabled(data, misc->proximity, enabled);

	case LIGHTSENSOR_IOCTL_SET_RATE:
		if (misc->proximity)
			return -ENOTTY;
		if (copy_from_user(&delay, argp, sizeof(delay)))
			return -EFAULT;
		if (delay <= 0)
			return -EINVAL;
		ret = em3071x_set_poll_rate(data, delay);
		return ret;

	default:
		return -ENOTTY;
	}
}

#ifdef CONFIG_COMPAT
static long em3071x_compat_ioctl(struct file *file, unsigned int command,
				 unsigned long argument)
{
	void __user *argp = compat_ptr(argument);

	switch (command) {
	case COMPAT_LIGHTSENSOR_IOCTL_GET_ENABLED:
		command = LIGHTSENSOR_IOCTL_GET_ENABLED;
		break;
	case COMPAT_LIGHTSENSOR_IOCTL_ENABLE:
		command = LIGHTSENSOR_IOCTL_ENABLE;
		break;
	case COMPAT_LIGHTSENSOR_IOCTL_SET_RATE:
		command = LIGHTSENSOR_IOCTL_SET_RATE;
		break;
	case COMPAT_PSENSOR_IOCTL_GET_ENABLED:
		command = PSENSOR_IOCTL_GET_ENABLED;
		break;
	case COMPAT_PSENSOR_IOCTL_ENABLE:
		command = PSENSOR_IOCTL_ENABLE;
		break;
	case COMPAT_PSENSOR_IOCTL_DISABLE:
		command = PSENSOR_IOCTL_DISABLE;
		break;
	default:
		return -ENOTTY;
	}

	return em3071x_ioctl(file, command, (unsigned long)argp);
}
#endif

static const struct file_operations em3071x_fops = {
	.owner = THIS_MODULE,
	.open = em3071x_open,
	.release = em3071x_release,
	.unlocked_ioctl = em3071x_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = em3071x_compat_ioctl,
#endif
	.llseek = no_llseek,
};

static int em3071x_register_input(struct em3071x_data *data, bool proximity)
{
	struct input_dev **input = proximity ? &data->ps_input : &data->als_input;
	int ret;

	*input = input_allocate_device();
	if (!*input)
		return -ENOMEM;

	(*input)->name = proximity ? "proximity" : "lightsensor-level";
	(*input)->id.bustype = BUS_I2C;
	(*input)->dev.parent = &data->client->dev;

	if (proximity) {
		input_set_abs_params(*input, ABS_DISTANCE, 0, 255, 0, 0);
	} else {
		input_set_abs_params(*input, ABS_MISC, 0, 7, 0, 0);
		input_set_abs_params(*input, ABS_TOOL_WIDTH, 10, 255, 0, 0);
	}

	ret = input_register_device(*input);
	if (ret) {
		input_free_device(*input);
		*input = NULL;
	}

	return ret;
}

static void em3071x_unregister_inputs(struct em3071x_data *data)
{
	if (data->ps_input) {
		input_unregister_device(data->ps_input);
		data->ps_input = NULL;
	}

	if (data->als_input) {
		input_unregister_device(data->als_input);
		data->als_input = NULL;
	}
}

static int em3071x_register_misc(struct em3071x_data *data, bool proximity)
{
	struct em3071x_misc *misc = proximity ? &data->ps_misc : &data->als_misc;
	int ret;

	misc->data = data;
	misc->proximity = proximity;
	misc->miscdev.minor = MISC_DYNAMIC_MINOR;
	misc->miscdev.name = proximity ? "psensor" : "lightsensor";
	misc->miscdev.fops = &em3071x_fops;
	misc->miscdev.parent = &data->client->dev;

	ret = misc_register(&misc->miscdev);
	if (!ret)
		misc->registered = true;
	return ret;
}

static void em3071x_unregister_misc(struct em3071x_data *data)
{
	if (data->ps_misc.registered) {
		misc_deregister(&data->ps_misc.miscdev);
		data->ps_misc.registered = false;
	}
	if (data->als_misc.registered) {
		misc_deregister(&data->als_misc.miscdev);
		data->als_misc.registered = false;
	}
}

static void em3071x_mark_removed(struct em3071x_data *data)
{
	mutex_lock(&data->control_lock);
	mutex_lock(&data->lock);
	data->removed = true;
	mutex_unlock(&data->lock);
	mutex_unlock(&data->control_lock);
}

static int em3071x_read_dt_u32(struct device *dev, const char *name,
			       u32 default_value, u32 *value)
{
	int ret;

	if (!device_property_present(dev, name)) {
		*value = default_value;
		return 0;
	}

	ret = device_property_read_u32(dev, name, value);
	if (ret)
		dev_err(dev, "invalid %s property: %d\n", name, ret);

	return ret;
}

static int em3071x_read_config(struct em3071x_data *data)
{
	u32 value;
	int ret;

	if (ps_example_led5 && !datasheet_ps_example) {
		dev_err(&data->client->dev,
			"ps_example_led5 requires datasheet_ps_example\n");
		return -EINVAL;
	}

	ret = em3071x_read_dt_u32(&data->client->dev, "poll_delay_ms",
				  EM3071X_DEFAULT_POLL_MS, &value);
	if (ret)
		return ret;
	data->poll_ms = clamp_val(value, 5, 200);

	ret = em3071x_read_dt_u32(&data->client->dev, "ps_threshold_low",
				  EM3071X_DEFAULT_PS_LOW, &value);
	if (ret || value > U8_MAX)
		return ret ? ret : -EINVAL;
	data->ps_threshold_low = value;

	ret = em3071x_read_dt_u32(&data->client->dev, "ps_threshold_high",
				  EM3071X_DEFAULT_PS_HIGH, &value);
	if (ret || value > U8_MAX)
		return ret ? ret : -EINVAL;
	data->ps_threshold_high = value;

	ret = em3071x_read_dt_u32(&data->client->dev, "ps_offset",
				  EM3071X_DEFAULT_PS_OFFSET, &value);
	if (ret)
		return ret;
	if (value > EM3071X_PS_OFFSET_MAX) {
		dev_err(&data->client->dev, "invalid ps_offset %u (maximum %u)\n",
			value, EM3071X_PS_OFFSET_MAX);
		return -EINVAL;
	}
	data->ps_offset = value;

	ret = em3071x_read_dt_u32(&data->client->dev, "ps_power",
				  datasheet_ps_example && !ps_example_led5 ?
				  EM3071X_EXAMPLE_PS_POWER :
				  EM3071X_DEFAULT_PS_POWER, &value);
	if (ret || value > 7)
		return ret ? ret : -EINVAL;
	data->ps_power = value;

	if (data->ps_threshold_low >= data->ps_threshold_high)
		return -EINVAL;

	return 0;
}

static void em3071x_stop(struct em3071x_data *data);

static int em3071x_probe(struct i2c_client *client,
			 const struct i2c_device_id *id)
{
	struct em3071x_data *data;
	u8 chip_id;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -EOPNOTSUPP;

	data = kzalloc(sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->client = client;
	kref_init(&data->refcount);
	mutex_init(&data->lock);
	mutex_init(&data->control_lock);
	INIT_DELAYED_WORK(&data->als_work, em3071x_als_work);
	INIT_DELAYED_WORK(&data->ps_work, em3071x_ps_work);
	i2c_set_clientdata(client, data);

	ret = em3071x_read_config(data);
	if (ret)
		goto err_put;

	ret = em3071x_read_reg(client, EM3071X_REG_ID, &chip_id);
	if (ret) {
		ret = dev_err_probe(&client->dev, ret, "failed to read chip id\n");
		goto err_put;
	}
	if (chip_id != EM3071X_ID) {
		ret = dev_err_probe(&client->dev, -ENODEV,
				    "unexpected chip id 0x%02x\n", chip_id);
		goto err_put;
	}

	mutex_lock(&data->lock);
	ret = em3071x_configure_registers(data);
	if (!ret && !datasheet_init)
		ret = em3071x_update_als(data, false);
	if (!ret && !datasheet_init)
		ret = em3071x_update_ps(data, false);
	mutex_unlock(&data->lock);
	if (ret) {
		ret = dev_err_probe(&client->dev, ret,
				    "failed to configure sensor\n");
		goto err_put;
	}

	ret = em3071x_register_input(data, false);
	if (ret)
		goto err_inputs;
	ret = em3071x_register_input(data, true);
	if (ret)
		goto err_inputs;

	ret = em3071x_register_misc(data, false);
	if (ret)
		goto err_inputs;
	ret = em3071x_register_misc(data, true);
	if (ret)
		goto err_misc;

	ret = sysfs_create_group(&client->dev.kobj, &em3071x_raw_group);
	if (ret)
		goto err_misc;

	dev_info(&client->dev,
		 "combined ALS/PS driver ready; poll=%ums thresholds=%u/%u\n",
		 data->poll_ms, data->ps_threshold_low,
		 data->ps_threshold_high);
	return 0;

err_misc:
	em3071x_mark_removed(data);
	em3071x_unregister_misc(data);
	em3071x_stop(data);
err_inputs:
	em3071x_unregister_inputs(data);
	ret = dev_err_probe(&client->dev, ret,
			    "failed to register sensor endpoints\n");
err_put:
	i2c_set_clientdata(client, NULL);
	kref_put(&data->refcount, em3071x_free);
	return ret;
}

static void em3071x_stop(struct em3071x_data *data)
{
	int ret;

	mutex_lock(&data->control_lock);
	cancel_delayed_work_sync(&data->als_work);
	cancel_delayed_work_sync(&data->ps_work);

	mutex_lock(&data->lock);
	data->als_enabled = false;
	data->ps_enabled = false;
	data->suspended = true;
	ret = em3071x_update_als(data, false);
	if (ret)
		dev_err(&data->client->dev, "failed to disable ALS on stop: %d\n",
			ret);
	ret = em3071x_update_ps(data, false);
	if (ret)
		dev_err(&data->client->dev, "failed to disable PS on stop: %d\n",
			ret);
	mutex_unlock(&data->lock);
	mutex_unlock(&data->control_lock);
}

static void em3071x_remove(struct i2c_client *client)
{
	struct em3071x_data *data = i2c_get_clientdata(client);

	sysfs_remove_group(&client->dev.kobj, &em3071x_raw_group);
	em3071x_mark_removed(data);
	em3071x_unregister_misc(data);
	em3071x_stop(data);
	em3071x_unregister_inputs(data);
	i2c_set_clientdata(client, NULL);
	kref_put(&data->refcount, em3071x_free);
}

static void em3071x_shutdown(struct i2c_client *client)
{
	struct em3071x_data *data = i2c_get_clientdata(client);

	em3071x_stop(data);
}

static int em3071x_suspend(struct device *dev)
{
	struct em3071x_data *data = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&data->control_lock);
	mutex_lock(&data->lock);
	data->suspended = true;
	mutex_unlock(&data->lock);

	cancel_delayed_work_sync(&data->als_work);
	cancel_delayed_work_sync(&data->ps_work);

	mutex_lock(&data->lock);
	ret = em3071x_update_als(data, false);
	if (!ret)
		ret = em3071x_update_ps(data, false);
	if (ret) {
		data->suspended = false;
		if (data->als_enabled) {
			int restore_ret = em3071x_update_als(data, true);

			if (restore_ret)
				dev_err(dev, "failed to restore ALS after suspend error: %d\n",
					restore_ret);
		}
		if (data->ps_enabled) {
			int restore_ret = em3071x_update_ps(data, true);

			if (restore_ret)
				dev_err(dev, "failed to restore PS after suspend error: %d\n",
					restore_ret);
		}
	}
	mutex_unlock(&data->lock);
	if (ret) {
		if (data->als_enabled)
			schedule_delayed_work(&data->als_work, 0);
		if (data->ps_enabled)
			schedule_delayed_work(&data->ps_work, 0);
		dev_err(dev, "failed to suspend sensor: %d\n", ret);
	}
	mutex_unlock(&data->control_lock);

	return ret;
}

static int em3071x_resume(struct device *dev)
{
	struct em3071x_data *data = dev_get_drvdata(dev);
	int ret = 0;

	mutex_lock(&data->control_lock);
	mutex_lock(&data->lock);
	data->suspended = false;
	if (data->als_enabled)
		ret = em3071x_update_als(data, true);
	if (!ret && data->ps_enabled)
		ret = em3071x_update_ps(data, true);
	if (!ret && data->als_enabled)
		ret = em3071x_report_als_locked(data);
	if (!ret && data->ps_enabled)
		ret = em3071x_report_ps_locked(data);
	if (ret) {
		int cleanup_ret;

		cleanup_ret = em3071x_update_als(data, false);
		if (cleanup_ret)
			dev_err(dev, "failed to disable ALS after resume error: %d\n",
				cleanup_ret);
		cleanup_ret = em3071x_update_ps(data, false);
		if (cleanup_ret)
			dev_err(dev, "failed to disable PS after resume error: %d\n",
				cleanup_ret);
		data->suspended = true;
	}
	mutex_unlock(&data->lock);

	if (!ret && data->als_enabled)
		schedule_delayed_work(&data->als_work, 0);
	if (!ret && data->ps_enabled)
		schedule_delayed_work(&data->ps_work, 0);
	mutex_unlock(&data->control_lock);

	if (ret)
		dev_err(dev, "failed to resume sensor: %d\n", ret);

	return ret;
}

static const struct dev_pm_ops em3071x_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(em3071x_suspend, em3071x_resume)
};

static const struct of_device_id em3071x_of_match[] = {
	{ .compatible = "ls_em3071x" },
	{}
};
MODULE_DEVICE_TABLE(of, em3071x_of_match);

static const struct i2c_device_id em3071x_id[] = {
	{ "ls_em3071x", 0 },
	{}
};
MODULE_DEVICE_TABLE(i2c, em3071x_id);

static struct i2c_driver em3071x_driver = {
	.probe = em3071x_probe,
	.remove = em3071x_remove,
	.shutdown = em3071x_shutdown,
	.id_table = em3071x_id,
	.driver = {
		.name = "em3071x_combined",
		.of_match_table = em3071x_of_match,
		.pm = &em3071x_pm_ops,
	},
};
module_i2c_driver(em3071x_driver);

MODULE_AUTHOR("OpenAI");
MODULE_DESCRIPTION("Experimental combined EM3071X ALS and proximity driver");
MODULE_LICENSE("GPL");
