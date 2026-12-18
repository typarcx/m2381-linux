/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_BOE_MEIZU20_PANEL_H
#define _LINUX_BOE_MEIZU20_PANEL_H

struct notifier_block;

enum boe_meizu20_panel_event {
	BOE_MEIZU20_PANEL_BLANK = 1,
	BOE_MEIZU20_PANEL_UNBLANK = 2,
	BOE_MEIZU20_PANEL_BLANK_LP = 3,
};

int boe_meizu20_panel_register_notifier(struct notifier_block *nb);
int boe_meizu20_panel_unregister_notifier(struct notifier_block *nb);

#endif
