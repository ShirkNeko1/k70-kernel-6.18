// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019-2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2023, Linaro Ltd
 */
#include <linux/auxiliary_bus.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/pm_wakeup.h>
#include <linux/property.h>
#include <linux/soc/qcom/pdr.h>
#include <linux/usb/typec_mux.h>
#include <linux/gpio/consumer.h>
#include <linux/soc/qcom/pmic_glink.h>
#include "ucsi.h"

#define PMIC_GLINK_MAX_PORTS		3

#define UCSI_BUF_SIZE                   48

#define MSG_TYPE_REQ_RESP               1
#define UCSI_BUF_SIZE                   48

#define UC_NOTIFY_RECEIVER_UCSI         0x0
#define UC_UCSI_READ_BUF_REQ            0x11
#define UC_UCSI_WRITE_BUF_REQ           0x12
#define UC_UCSI_USBC_NOTIFY_IND         0x13

struct ucsi_read_buf_req_msg {
	struct pmic_glink_hdr   hdr;
};

struct ucsi_read_buf_resp_msg {
	struct pmic_glink_hdr   hdr;
	u8                      buf[UCSI_BUF_SIZE];
	u32                     ret_code;
};

struct ucsi_write_buf_req_msg {
	struct pmic_glink_hdr   hdr;
	u8                      buf[UCSI_BUF_SIZE];
	u32                     reserved;
};

struct ucsi_write_buf_resp_msg {
	struct pmic_glink_hdr   hdr;
	u32                     ret_code;
};

struct ucsi_notify_ind_msg {
	struct pmic_glink_hdr   hdr;
	u32                     notification;
	u32                     receiver;
	u32                     reserved;
};

struct pmic_glink_ucsi {
	struct device *dev;

	struct gpio_desc *port_orientation[PMIC_GLINK_MAX_PORTS];

	struct pmic_glink_client *client;

	struct ucsi *ucsi;
	struct completion read_ack;
	struct completion write_ack;
	struct mutex lock;	/* protects concurrent access to PMIC Glink interface */

	struct work_struct notify_work;
	struct delayed_work register_work;
	spinlock_t state_lock;
	bool ucsi_registered;
	bool pd_running;
	/* state_lock protects the active Vermeer transaction and its result. */
	struct completion *pending_ack;
	struct completion *drain_ack;
	bool restart;
	bool removing;
	unsigned int retries;
	unsigned int recovery_attempts;
	int ack_status;

	u8 read_buf[UCSI_BUF_SIZE];
};

static void pmic_glink_ucsi_restart_locked(struct pmic_glink_ucsi *ucsi)
{
	lockdep_assert_held(&ucsi->state_lock);
	ucsi->restart = true;
	/* A write ACK can precede the separate UCSI command completion. */
	set_bit(UCSI_PPM_OFFLINE, &ucsi->ucsi->flags);
	complete(&ucsi->ucsi->complete);
}

/*
 * The caller holds the transport mutex across send and wait. GLINK RX and
 * service loss run under the client's spinlock and must never take it.
 */
static int pmic_glink_ucsi_xfer(struct pmic_glink_ucsi *ucsi, void *req,
				size_t len, struct completion *ack, bool probe)
{
	bool track = ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK;
	unsigned long flags;
	int ret;

	lockdep_assert_held(&ucsi->lock);
	reinit_completion(ack);
	if (track) {
		spin_lock_irqsave(&ucsi->state_lock, flags);
		if (!ucsi->pd_running || (probe && !ucsi->drain_ack)) {
			spin_unlock_irqrestore(&ucsi->state_lock, flags);
			return -ENOTCONN;
		}
		/* No transaction ID: do not reuse a timed-out request slot. */
		if (ucsi->restart && !probe) {
			ret = ucsi->drain_ack ? -EAGAIN : -ENOTCONN;
			spin_unlock_irqrestore(&ucsi->state_lock, flags);
			return ret;
		}
		ucsi->pending_ack = ack;
		ucsi->ack_status = -ETIMEDOUT;
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
	}

	ret = pmic_glink_send(ucsi->client, req, len);
	if (ret >= 0) {
		ret = wait_for_completion_timeout(ack, 5 * HZ) ? 0 : -ETIMEDOUT;
		if (!track)
			goto out;

		spin_lock_irqsave(&ucsi->state_lock, flags);
		/* An ACK can win the lock just after the timer expires. */
		if (!ucsi->pending_ack)
			ret = ucsi->ack_status;
		else if (ret == -ETIMEDOUT && probe) {
			/* The original reply may have arrived during this probe. */
			if (!ucsi->drain_ack)
				ucsi->drain_ack = ack;
		} else if (ret == -ETIMEDOUT) {
			ucsi->drain_ack = ack;
			pmic_glink_ucsi_restart_locked(ucsi);
			/* Allow a late reply, but never depend on its arrival. */
			mod_delayed_work(system_freezable_wq, &ucsi->register_work,
					 msecs_to_jiffies(250));
		}
		/* Only a live port, not a successful probe, replenishes retries. */
		if (!ret && !probe && READ_ONCE(ucsi->ucsi->ntfy)) {
			ucsi->recovery_attempts = 0;
			ucsi->retries = 0;
		}
		ucsi->pending_ack = NULL;
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
	} else if (track) {
		/* A failed send did not put a request on the wire. */
		spin_lock_irqsave(&ucsi->state_lock, flags);
		ucsi->pending_ack = NULL;
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
	}
out:
	if (ret)
		dev_err_ratelimited(ucsi->dev, "UCSI %s failed: %d\n",
				    ack == &ucsi->read_ack ? "read" : "write", ret);
	return ret;
}

static int pmic_glink_ucsi_read(struct ucsi *__ucsi, unsigned int offset,
				void *val, size_t val_len)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(__ucsi);
	struct ucsi_read_buf_req_msg req = {};
	int ret;

	req.hdr.owner = PMIC_GLINK_OWNER_USBC;
	req.hdr.type = MSG_TYPE_REQ_RESP;
	req.hdr.opcode = UC_UCSI_READ_BUF_REQ;

	mutex_lock(&ucsi->lock);
	ret = pmic_glink_ucsi_xfer(ucsi, &req, sizeof(req), &ucsi->read_ack, false);
	if (!ret)
		memcpy(val, &ucsi->read_buf[offset], val_len);
	mutex_unlock(&ucsi->lock);

	return ret;
}

static int pmic_glink_ucsi_read_version(struct ucsi *ucsi, u16 *version)
{
	return pmic_glink_ucsi_read(ucsi, UCSI_VERSION, version, sizeof(*version));
}

static int pmic_glink_ucsi_read_cci(struct ucsi *ucsi, u32 *cci)
{
	return pmic_glink_ucsi_read(ucsi, UCSI_CCI, cci, sizeof(*cci));
}

static int pmic_glink_ucsi_read_message_in(struct ucsi *ucsi, void *val, size_t val_len)
{
	return pmic_glink_ucsi_read(ucsi, UCSI_MESSAGE_IN, val, val_len);
}

static int pmic_glink_ucsi_locked_write(struct pmic_glink_ucsi *ucsi, unsigned int offset,
					const void *val, size_t val_len)
{
	struct ucsi_write_buf_req_msg req = {};

	req.hdr.owner = PMIC_GLINK_OWNER_USBC;
	req.hdr.type = MSG_TYPE_REQ_RESP;
	req.hdr.opcode = UC_UCSI_WRITE_BUF_REQ;
	memcpy(&req.buf[offset], val, val_len);

	return pmic_glink_ucsi_xfer(ucsi, &req, sizeof(req), &ucsi->write_ack, false);
}

static int pmic_glink_ucsi_async_control(struct ucsi *__ucsi, u64 command)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(__ucsi);
	int ret;

	mutex_lock(&ucsi->lock);
	ret = pmic_glink_ucsi_locked_write(ucsi, UCSI_CONTROL, &command, sizeof(command));
	mutex_unlock(&ucsi->lock);

	return ret;
}

static void pmic_glink_ucsi_update_connector(struct ucsi_connector *con)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(con->ucsi);

	if (con->num > PMIC_GLINK_MAX_PORTS ||
	    !ucsi->port_orientation[con->num - 1])
		return;

	con->typec_cap.orientation_aware = true;
}

static void pmic_glink_ucsi_connector_status(struct ucsi_connector *con)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(con->ucsi);
	int orientation;

	if (!UCSI_CONSTAT(con, CONNECTED)) {
		typec_set_orientation(con->port, TYPEC_ORIENTATION_NONE);
		return;
	}

	if (con->num > PMIC_GLINK_MAX_PORTS ||
	    !ucsi->port_orientation[con->num - 1])
		return;

	orientation = gpiod_get_value(ucsi->port_orientation[con->num - 1]);
	if (orientation >= 0) {
		typec_set_orientation(con->port,
				      orientation ?
				      TYPEC_ORIENTATION_REVERSE :
				      TYPEC_ORIENTATION_NORMAL);
	}
}

static const struct ucsi_operations pmic_glink_ucsi_ops = {
	.read_version = pmic_glink_ucsi_read_version,
	.read_cci = pmic_glink_ucsi_read_cci,
	.poll_cci = pmic_glink_ucsi_read_cci,
	.read_message_in = pmic_glink_ucsi_read_message_in,
	.sync_control = ucsi_sync_control_common,
	.async_control = pmic_glink_ucsi_async_control,
	.update_connector = pmic_glink_ucsi_update_connector,
	.connector_status = pmic_glink_ucsi_connector_status,
};

static void pmic_glink_ucsi_ack(struct pmic_glink_ucsi *ucsi, struct completion *ack,
				const u8 *buf, int status)
{
	bool track = ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK;
	unsigned long flags;

	if (track) {
		spin_lock_irqsave(&ucsi->state_lock, flags);
		if (ucsi->drain_ack == ack) {
			/* Discard stale data and re-read the port after recovery. */
			ucsi->drain_ack = NULL;
			pmic_glink_ucsi_restart_locked(ucsi);
			mod_delayed_work(system_freezable_wq, &ucsi->register_work, 0);
			goto unlock;
		}
		if (ucsi->pending_ack != ack)
			goto unlock;
		ucsi->pending_ack = NULL;
		ucsi->ack_status = status;
	} else if (status) {
		return;
	}

	if (!status && buf)
		memcpy(ucsi->read_buf, buf, UCSI_BUF_SIZE);
	complete(ack);
unlock:
	if (track)
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
}

static void pmic_glink_ucsi_notify(struct work_struct *work)
{
	struct pmic_glink_ucsi *ucsi = container_of(work, struct pmic_glink_ucsi, notify_work);
	u32 cci;
	int ret;

	ret = pmic_glink_ucsi_read(ucsi->ucsi, UCSI_CCI, &cci, sizeof(cci));
	if (ret) {
		dev_err(ucsi->dev, "failed to read CCI on notification\n");
		return;
	}

	if (!(ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK)) {
		ucsi_notify_common(ucsi->ucsi, cci);
		return;
	}

	/*
	 * Serialize CCI dispatch with service loss. The registration worker
	 * drains this work before opening a new transport session.
	 */
	spin_lock_irq(&ucsi->state_lock);
	if (!ucsi->restart && ucsi->pd_running)
		ucsi_notify_common(ucsi->ucsi, cci);
	spin_unlock_irq(&ucsi->state_lock);
}

/*
 * A timed-out read cannot satisfy a write ACK and vice versa. With the
 * old ports removed, probe the opposite opcode, ignoring any read data.
 * The ordinary UCSI initialization still has to reset the PPM and query
 * the connectors. Never replay an interrupted role or power command.
 */
static int pmic_glink_ucsi_recover(struct pmic_glink_ucsi *ucsi, bool lost_read)
{
	struct ucsi_write_buf_req_msg disable = {};
	struct ucsi_read_buf_req_msg read = {};
	int ret;

	mutex_lock(&ucsi->lock);
	if (lost_read) {
		disable.hdr.owner = PMIC_GLINK_OWNER_USBC;
		disable.hdr.type = MSG_TYPE_REQ_RESP;
		disable.hdr.opcode = UC_UCSI_WRITE_BUF_REQ;
		disable.buf[UCSI_CONTROL] = UCSI_SET_NOTIFICATION_ENABLE;
		ret = pmic_glink_ucsi_xfer(ucsi, &disable, sizeof(disable),
					   &ucsi->write_ack, true);
	} else {
		read.hdr.owner = PMIC_GLINK_OWNER_USBC;
		read.hdr.type = MSG_TYPE_REQ_RESP;
		read.hdr.opcode = UC_UCSI_READ_BUF_REQ;
		ret = pmic_glink_ucsi_xfer(ucsi, &read, sizeof(read), &ucsi->read_ack, true);
	}
	mutex_unlock(&ucsi->lock);
	return ret;
}

static void pmic_glink_ucsi_register(struct work_struct *work)
{
	struct pmic_glink_ucsi *ucsi = container_of(to_delayed_work(work),
						   struct pmic_glink_ucsi, register_work);
	bool track = ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK;
	unsigned long flags;
	bool pd_running, restart;
	int ret;

	spin_lock_irqsave(&ucsi->state_lock, flags);
	pd_running = ucsi->pd_running;
	restart = ucsi->restart;
	spin_unlock_irqrestore(&ucsi->state_lock, flags);

	/*
	 * DOWN followed by UP can coalesce into one execution. Keep the
	 * transport closed until every user of the old ports has drained.
	 */
	if (track && restart) {
		cancel_work_sync(&ucsi->notify_work);
		if (ucsi->ucsi_registered) {
			ucsi_unregister(ucsi->ucsi);
			ucsi->ucsi_registered = false;
		}
		spin_lock_irqsave(&ucsi->state_lock, flags);
		if (ucsi->drain_ack) {
			bool lost_read = ucsi->drain_ack == &ucsi->read_ack;

			if (ucsi->recovery_attempts >= 3) {
				spin_unlock_irqrestore(&ucsi->state_lock, flags);
				return;
			}
			ucsi->recovery_attempts++;
			spin_unlock_irqrestore(&ucsi->state_lock, flags);
			ret = pmic_glink_ucsi_recover(ucsi, lost_read);
			spin_lock_irqsave(&ucsi->state_lock, flags);
			/* DOWN or the original ACK may have raced the probe. */
			if (ucsi->drain_ack && ret) {
				if (ucsi->recovery_attempts < 3)
					mod_delayed_work(system_freezable_wq, &ucsi->register_work,
							 msecs_to_jiffies(1000));
				spin_unlock_irqrestore(&ucsi->state_lock, flags);
				return;
			}
			ucsi->drain_ack = NULL;
		}
		clear_bit(UCSI_PPM_OFFLINE, &ucsi->ucsi->flags);
		ucsi->restart = false;
		pd_running = ucsi->pd_running;
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
	}

	if (!ucsi->ucsi_registered && pd_running) {
		ret = ucsi_register(ucsi->ucsi);
		if (track && ret) {
			spin_lock_irqsave(&ucsi->state_lock, flags);
			if (ucsi->pd_running && !ucsi->restart && !ucsi->drain_ack &&
			    ucsi->retries < 3) {
				ucsi->retries++;
				mod_delayed_work(system_freezable_wq, &ucsi->register_work,
						 msecs_to_jiffies(250 * ucsi->retries));
			}
			spin_unlock_irqrestore(&ucsi->state_lock, flags);
			return;
		}
		ucsi->ucsi_registered = true;
	} else if (ucsi->ucsi_registered && !pd_running) {
		ucsi_unregister(ucsi->ucsi);
		ucsi->ucsi_registered = false;
	}
}

static void pmic_glink_ucsi_callback(const void *data, size_t len, void *priv)
{
	struct pmic_glink_ucsi *ucsi = priv;
	const struct pmic_glink_hdr *hdr = data;

	switch (le32_to_cpu(hdr->opcode)) {
	case UC_UCSI_READ_BUF_REQ: {
		const struct ucsi_read_buf_resp_msg *resp = data;

		if (len < sizeof(*resp))
			pmic_glink_ucsi_ack(ucsi, &ucsi->read_ack, NULL, -EMSGSIZE);
		else
			pmic_glink_ucsi_ack(ucsi, &ucsi->read_ack, resp->buf,
					    resp->ret_code ? -EIO : 0);
		break;
	}
	case UC_UCSI_WRITE_BUF_REQ: {
		const struct ucsi_write_buf_resp_msg *resp = data;
		int status = len < sizeof(*resp) ? -EMSGSIZE : (resp->ret_code ? -EIO : 0);

		pmic_glink_ucsi_ack(ucsi, &ucsi->write_ack, NULL, status);
		break;
	}
	case UC_UCSI_USBC_NOTIFY_IND:
		if (ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK) {
			unsigned long flags;

			spin_lock_irqsave(&ucsi->state_lock, flags);
			if (ucsi->pd_running && ucsi->drain_ack && !ucsi->pending_ack &&
			    ucsi->recovery_attempts >= 3) {
				ucsi->recovery_attempts = 0;
				mod_delayed_work(system_freezable_wq, &ucsi->register_work, 0);
			}
			spin_unlock_irqrestore(&ucsi->state_lock, flags);
		}
		schedule_work(&ucsi->notify_work);
		break;
	}
}

static void pmic_glink_ucsi_pdr_notify(void *priv, int state)
{
	struct pmic_glink_ucsi *ucsi = priv;
	unsigned long flags;

	spin_lock_irqsave(&ucsi->state_lock, flags);
	ucsi->pd_running = !ucsi->removing && state == SERVREG_SERVICE_STATE_UP;
	if (!ucsi->pd_running && (ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK)) {
		pmic_glink_ucsi_restart_locked(ucsi);
		ucsi->drain_ack = NULL;
		ucsi->recovery_attempts = 0;
		ucsi->retries = 0;
	}
	if (!ucsi->pd_running && ucsi->pending_ack) {
		ucsi->ack_status = -ECONNRESET;
		complete(ucsi->pending_ack);
		ucsi->pending_ack = NULL;
	}
	spin_unlock_irqrestore(&ucsi->state_lock, flags);
	if (READ_ONCE(ucsi->removing))
		return;
	if (ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK)
		mod_delayed_work(system_freezable_wq, &ucsi->register_work, 0);
	else
		schedule_delayed_work(&ucsi->register_work, 0);
}

static void pmic_glink_ucsi_destroy(void *data)
{
	struct pmic_glink_ucsi *ucsi = data;

	/* Drain the work items before ucsi_destroy() frees the ucsi instance */
	cancel_work_sync(&ucsi->notify_work);
	cancel_delayed_work_sync(&ucsi->register_work);

	/* Protect to make sure we're not in a middle of a transaction from a glink callback */
	mutex_lock(&ucsi->lock);
	ucsi_destroy(ucsi->ucsi);
	mutex_unlock(&ucsi->lock);
}

static unsigned long quirk_sc8180x = UCSI_NO_PARTNER_PDOS;
static unsigned long quirk_sc8280xp = UCSI_NO_PARTNER_PDOS | UCSI_DELAY_DEVICE_PDOS;
static unsigned long quirk_sm8450 = UCSI_DELAY_DEVICE_PDOS;

static const struct of_device_id pmic_glink_ucsi_of_quirks[] = {
	{ .compatible = "qcom,qcm6490-pmic-glink", .data = &quirk_sc8280xp, },
	{ .compatible = "qcom,sc8180x-pmic-glink", .data = &quirk_sc8180x, },
	{ .compatible = "qcom,sc8280xp-pmic-glink", .data = &quirk_sc8280xp, },
	{ .compatible = "qcom,sm8350-pmic-glink", .data = &quirk_sc8180x, },
	{ .compatible = "qcom,sm8450-pmic-glink", .data = &quirk_sm8450, },
	{ .compatible = "qcom,sm8550-pmic-glink", .data = &quirk_sm8450, },
	{}
};

static int pmic_glink_ucsi_probe(struct auxiliary_device *adev,
				 const struct auxiliary_device_id *id)
{
	struct pmic_glink_ucsi *ucsi;
	struct device *dev = &adev->dev;
	const struct of_device_id *match;
	int ret;

	ucsi = devm_kzalloc(dev, sizeof(*ucsi), GFP_KERNEL);
	if (!ucsi)
		return -ENOMEM;

	ucsi->dev = dev;
	dev_set_drvdata(dev, ucsi);

	INIT_WORK(&ucsi->notify_work, pmic_glink_ucsi_notify);
	INIT_DELAYED_WORK(&ucsi->register_work, pmic_glink_ucsi_register);
	init_completion(&ucsi->read_ack);
	init_completion(&ucsi->write_ack);
	spin_lock_init(&ucsi->state_lock);
	mutex_init(&ucsi->lock);

	ucsi->ucsi = ucsi_create(dev, &pmic_glink_ucsi_ops);
	if (IS_ERR(ucsi->ucsi))
		return PTR_ERR(ucsi->ucsi);

	/* Make sure we destroy *after* pmic_glink unregister */
	ret = devm_add_action_or_reset(dev, pmic_glink_ucsi_destroy, ucsi);
	if (ret)
		return ret;

	match = of_match_device(pmic_glink_ucsi_of_quirks, dev->parent);
	if (match)
		ucsi->ucsi->quirks = *(unsigned long *)match->data;

	if (IS_ENABLED(CONFIG_XIAOMI_VERMEER) &&
	    of_machine_is_compatible("xiaomi,vermeer") &&
	    of_device_is_compatible(dev->parent->of_node, "qcom,sm8550-pmic-glink")) {
		ret = devm_device_init_wakeup(dev);
		if (ret)
			return ret;
		ucsi->ucsi->quirks |= UCSI_FREEZE_CONNECTOR_WORK;
	}

	ucsi_set_drvdata(ucsi->ucsi, ucsi);

	device_for_each_child_node_scoped(dev, fwnode) {
		struct gpio_desc *desc;
		u32 port;

		ret = fwnode_property_read_u32(fwnode, "reg", &port);
		if (ret < 0) {
			dev_err(dev, "missing reg property of %pOFn\n", fwnode);
			return ret;
		}

		if (port >= PMIC_GLINK_MAX_PORTS) {
			dev_warn(dev, "invalid connector number, ignoring\n");
			continue;
		}

		desc = devm_gpiod_get_index_optional(&adev->dev, "orientation", port, GPIOD_IN);

		/* If GPIO isn't found, continue */
		if (!desc)
			continue;

		if (IS_ERR(desc))
			return dev_err_probe(dev, PTR_ERR(desc),
					     "unable to acquire orientation gpio\n");

		ucsi->port_orientation[port] = desc;
	}

	ucsi->client = devm_pmic_glink_client_alloc(dev, PMIC_GLINK_OWNER_USBC,
						    pmic_glink_ucsi_callback,
						    pmic_glink_ucsi_pdr_notify,
						    ucsi);
	if (IS_ERR(ucsi->client))
		return PTR_ERR(ucsi->client);

	pmic_glink_client_register(ucsi->client);

	return 0;
}

static void pmic_glink_ucsi_remove(struct auxiliary_device *adev)
{
	struct pmic_glink_ucsi *ucsi = dev_get_drvdata(&adev->dev);

	if (ucsi->ucsi->quirks & UCSI_FREEZE_CONNECTOR_WORK) {
		/* Abort waits before disabling the work that delivers completion. */
		spin_lock_irq(&ucsi->state_lock);
		WRITE_ONCE(ucsi->removing, true);
		spin_unlock_irq(&ucsi->state_lock);
		pmic_glink_ucsi_pdr_notify(ucsi, SERVREG_SERVICE_STATE_DOWN);
	}

	/* Callbacks can queue work until devres releases the client */
	disable_work_sync(&ucsi->notify_work);
	disable_delayed_work_sync(&ucsi->register_work);

	/* register_work may have unregistered the instance already */
	if (ucsi->ucsi_registered) {
		ucsi->ucsi_registered = false;
		ucsi_unregister(ucsi->ucsi);
	}
}

static const struct auxiliary_device_id pmic_glink_ucsi_id_table[] = {
	{ .name = "pmic_glink.ucsi", },
	{},
};
MODULE_DEVICE_TABLE(auxiliary, pmic_glink_ucsi_id_table);

static struct auxiliary_driver pmic_glink_ucsi_driver = {
	.name = "pmic_glink_ucsi",
	.probe = pmic_glink_ucsi_probe,
	.remove = pmic_glink_ucsi_remove,
	.id_table = pmic_glink_ucsi_id_table,
};

module_auxiliary_driver(pmic_glink_ucsi_driver);

MODULE_DESCRIPTION("Qualcomm PMIC GLINK UCSI driver");
MODULE_LICENSE("GPL");
