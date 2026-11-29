/*
 * This file is part of roccat-tools.
 *
 * roccat-tools is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 *
 * roccat-tools is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with roccat-tools. If not, see <http://www.gnu.org/licenses/>.
 */

#include "kova2016_button_identifier.h"
#include "kova2016_device.h"
#include "kova2016_profile.h"
#include "kova2016_profile_buttons.h"
#include "kova2016_special.h"
#include "roccat_device_hidraw.h"
#include "i18n.h"
#include <string.h>

typedef struct {
	RoccatDevice *device;
	Kova2016ProfileButtons *assignments;
	GtkWidget *status;
	GtkWidget *labels[KOVA2016_PHYSICAL_BUTTON_NUM];
	guint mouse_source;
	guint keyboard_source;
	guint last_match;
	guint8 mouse_buttons;
	guint8 keyboard[8];
	gboolean easyshift_known;
	gboolean easyshift;
} ButtonIdentifier;

static guint row_mask(guint index) {
	return 1u << (index % KOVA2016_PHYSICAL_BUTTON_NUM);
}

static gboolean layer_matches(ButtonIdentifier const *identifier, guint index) {
	return !identifier->easyshift_known ||
			identifier->easyshift == (index >= KOVA2016_BUTTON_INDEX_SHIFT_LEFT);
}

static guint action_mask(ButtonIdentifier const *identifier, guint first, guint last) {
	guint mask = 0;
	guint i;

	for (i = 0; i < KOVA2016_PROFILE_BUTTON_NUM; ++i) {
		guint type = identifier->assignments->buttons[i].type;

		if (type >= first && type <= last && layer_matches(identifier, i))
			mask |= row_mask(i);
	}
	return mask;
}

static guint mouse_report(ButtonIdentifier *identifier, guint8 const *report) {
	static guint const types[] = {
		KOVA2016_BUTTON_TYPE_CLICK,
		KOVA2016_BUTTON_TYPE_MENU,
		KOVA2016_BUTTON_TYPE_UNIVERSAL_SCROLLING,
		KOVA2016_BUTTON_TYPE_BROWSER_BACKWARD,
		KOVA2016_BUTTON_TYPE_BROWSER_FORWARD,
	};
	guint8 pressed = report[1] & ~identifier->mouse_buttons;
	gint8 vertical_wheel = report[6];
	guint mask = 0;
	guint i;

	identifier->mouse_buttons = report[1];
	for (i = 0; i < G_N_ELEMENTS(types); ++i) {
		if (pressed & (1u << i))
			mask |= action_mask(identifier, types[i], types[i]);
	}

	if (vertical_wheel) {
		guint type = vertical_wheel > 0 ? KOVA2016_BUTTON_TYPE_SCROLL_UP : KOVA2016_BUTTON_TYPE_SCROLL_DOWN;
		mask |= action_mask(identifier, type, type);
	}
	return mask;
}

static guint8 shortcut_hid_modifiers(guint8 modifier) {
	/* The Kova shortcut format orders Shift before Ctrl and starts at bit 1. */
	return ((modifier & (1u << ROCCAT_BUTTON_MODIFIER_BIT_CTRL)) >> 2) |
			(modifier & (1u << ROCCAT_BUTTON_MODIFIER_BIT_SHIFT)) |
			((modifier & (1u << ROCCAT_BUTTON_MODIFIER_BIT_ALT)) >> 1) |
			((modifier & (1u << ROCCAT_BUTTON_MODIFIER_BIT_WIN)) >> 1);
}

static gboolean key_present(guint8 const *report, guint8 key) {
	/* The first byte is the HID modifier mask. Byte 1 is reserved. */
	return key && memchr(report + 2, key, 6) != NULL;
}

static guint keyboard_report(ButtonIdentifier *identifier, guint8 const *report) {
	static guint8 const keys[] = { 0x4a, 0x4d, 0x4b, 0x4e }; /* Home, End, Page Up, Page Down */
	guint8 pressed_modifiers = report[0] & ~identifier->keyboard[0];
	guint mask = 0;
	guint i;

	for (i = 0; i < KOVA2016_PROFILE_BUTTON_NUM; ++i) {
		RoccatButton const *button = &identifier->assignments->buttons[i];
		guint8 key = 0;
		guint8 modifiers = 0;

		if (!layer_matches(identifier, i))
			continue;

		switch (button->type) {
		case KOVA2016_BUTTON_TYPE_HOME:
		case KOVA2016_BUTTON_TYPE_END:
		case KOVA2016_BUTTON_TYPE_PAGE_UP:
		case KOVA2016_BUTTON_TYPE_PAGE_DOWN:
			key = keys[button->type - KOVA2016_BUTTON_TYPE_HOME];
			break;
		case KOVA2016_BUTTON_TYPE_LEFT_CTRL:
		case KOVA2016_BUTTON_TYPE_LEFT_SHIFT:
		case KOVA2016_BUTTON_TYPE_LEFT_ALT:
			modifiers = 1u << (button->type - KOVA2016_BUTTON_TYPE_LEFT_CTRL);
			break;
		case KOVA2016_BUTTON_TYPE_SHORTCUT:
			key = button->key;
			modifiers = shortcut_hid_modifiers(button->modifier);
			break;
		default:
			continue;
		}

		if (report[0] != modifiers)
			continue;
		if (key ? key_present(report, key) && !key_present(identifier->keyboard, key) :
				modifiers && (pressed_modifiers & modifiers))
			mask |= row_mask(i);
	}

	memcpy(identifier->keyboard, report, sizeof(identifier->keyboard));
	return mask;
}

static guint multimedia_mask(ButtonIdentifier const *identifier, guint usage, guint subtype) {
	static struct {
		guint16 usage;
		Kova2016SpecialSubtypeMultimedia subtype;
		Kova2016ButtonType type;
	} const actions[] = {
		{ 0x00b5, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_NEXT_TRACK, KOVA2016_BUTTON_TYPE_NEXT_TRACK },
		{ 0x00b6, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_PREV_TRACK, KOVA2016_BUTTON_TYPE_PREV_TRACK },
		{ 0x00b7, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_STOP, KOVA2016_BUTTON_TYPE_STOP },
		{ 0x00cd, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_PLAY_PAUSE, KOVA2016_BUTTON_TYPE_PLAY_PAUSE },
		{ 0x00e2, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_MUTE_MASTER, KOVA2016_BUTTON_TYPE_MUTE_MASTER },
		{ 0x00e9, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_VOLUME_UP, KOVA2016_BUTTON_TYPE_VOLUME_UP },
		{ 0x00ea, KOVA2016_SPECIAL_SUBTYPE_MULTIMEDIA_VOLUME_DOWN, KOVA2016_BUTTON_TYPE_VOLUME_DOWN },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(actions); ++i) {
		if (usage == actions[i].usage || subtype == actions[i].subtype)
			return action_mask(identifier, actions[i].type, actions[i].type);
	}
	return 0;
}

static guint special_report(ButtonIdentifier *identifier, Kova2016Special const *report) {
	guint button = 0;

	switch (report->type) {
	case KOVA2016_SPECIAL_TYPE_EASYSHIFT:
		if (report->data2 != KOVA2016_SPECIAL_ACTION_PRESS && report->data2 != KOVA2016_SPECIAL_ACTION_RELEASE)
			return 0;
		identifier->easyshift_known = TRUE;
		identifier->easyshift = report->data2 == KOVA2016_SPECIAL_ACTION_PRESS;
		if (identifier->easyshift)
			button = report->data1;
		break;
	case KOVA2016_SPECIAL_TYPE_OPEN_APPLICATION:
	case KOVA2016_SPECIAL_TYPE_TIMER_START:
		if (report->data2 == KOVA2016_SPECIAL_ACTION_PRESS)
			button = report->data1;
		break;
	case KOVA2016_SPECIAL_TYPE_OPEN:
		button = report->data2;
		break;
	case KOVA2016_SPECIAL_TYPE_CPI:
		return action_mask(identifier, KOVA2016_BUTTON_TYPE_CPI_CYCLE, KOVA2016_BUTTON_TYPE_CPI_DOWN);
	case KOVA2016_SPECIAL_TYPE_MULTIMEDIA:
		if (report->data2 == KOVA2016_SPECIAL_ACTION_PRESS)
			return multimedia_mask(identifier, 0, report->data1);
		break;
	case KOVA2016_SPECIAL_TYPE_RAD_EASYAIM:
		return action_mask(identifier, KOVA2016_BUTTON_TYPE_EASYAIM_1, KOVA2016_BUTTON_TYPE_EASYAIM_5) |
				action_mask(identifier, KOVA2016_BUTTON_TYPE_EASYAIM_CUSTOM, KOVA2016_BUTTON_TYPE_EASYAIM_CUSTOM) |
				action_mask(identifier, KOVA2016_BUTTON_TYPE_EASYAIM_200, KOVA2016_BUTTON_TYPE_EASYAIM_200);
	default:
		break;
	}
	return button > 0 && button <= KOVA2016_PROFILE_BUTTON_NUM ? row_mask(button - 1) : 0;
}

void kova2016_button_identifier_highlight(GtkWidget *label, gboolean highlighted) {
	PangoAttrList *attributes = NULL;

	if (highlighted) {
		attributes = pango_attr_list_new();
		pango_attr_list_insert(attributes, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
	}

	gtk_label_set_attributes(GTK_LABEL(label), attributes);
	gtk_widget_set_state(gtk_widget_get_parent(label), highlighted ? GTK_STATE_SELECTED : GTK_STATE_NORMAL);
	gtk_widget_set_state(label, highlighted ? GTK_STATE_SELECTED : GTK_STATE_NORMAL);
	if (attributes)
		pango_attr_list_unref(attributes);
}

static void show_matches(ButtonIdentifier *identifier, guint mask) {
	guint i;

	if (!mask || mask == identifier->last_match)
		return;

	for (i = 0; i < KOVA2016_PHYSICAL_BUTTON_NUM; ++i)
		kova2016_button_identifier_highlight(identifier->labels[i], mask & row_mask(i));

	identifier->last_match = mask;
	gtk_label_set_text(GTK_LABEL(identifier->status), (mask & (mask - 1)) ?
			_("Multiple buttons share this action.") : _("Matching button highlighted."));
}

static void load_assignments(ButtonIdentifier *identifier, guint index, GError **error) {
	g_clear_pointer(&identifier->assignments, g_free);
	identifier->assignments = kova2016_profile_buttons_read(identifier->device, index, error);
	identifier->easyshift_known = FALSE;
}

static gboolean read_report(GIOChannel *channel, GIOCondition condition, ButtonIdentifier *identifier, gboolean keyboard) {
	guint *source = keyboard ? &identifier->keyboard_source : &identifier->mouse_source;
	guint8 report[64];
	gsize length = 0;
	GError *error = NULL;
	GIOStatus status = G_IO_STATUS_ERROR;
	guint mask = 0;

	if (!(condition & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)))
		status = g_io_channel_read_chars(channel, (gchar *)report, sizeof(report), &length, NULL);
	if (status == G_IO_STATUS_AGAIN)
		return G_SOURCE_CONTINUE;
	if (status != G_IO_STATUS_NORMAL) {
		*source = 0;
		gtk_label_set_text(GTK_LABEL(identifier->status), _("A mouse input interface disconnected."));
		return G_SOURCE_REMOVE;
	}

	if (keyboard) {
		if (identifier->assignments && length == sizeof(identifier->keyboard))
			mask = keyboard_report(identifier, report);
	} else if (length >= 7 && report[0] == KOVA2016_REPORT_ID_MOUSE) {
		if (identifier->assignments)
			mask = mouse_report(identifier, report);
	} else if (length >= 3 && report[0] == KOVA2016_REPORT_ID_2) {
		if (identifier->assignments)
			mask = multimedia_mask(identifier, report[1] | (report[2] << 8), 0);
	} else if (length >= sizeof(Kova2016Special) && report[0] == KOVA2016_REPORT_ID_SPECIAL) {
		Kova2016Special const *special = (Kova2016Special const *)report;

		if (special->type == KOVA2016_SPECIAL_TYPE_PROFILE &&
				special->data1 > 0 && special->data1 <= KOVA2016_PROFILE_NUM) {
			load_assignments(identifier, special->data1 - 1, &error);
			if (!identifier->assignments)
				gtk_label_set_text(GTK_LABEL(identifier->status), _("Could not read the active profile."));
			g_clear_error(&error);
		} else if (identifier->assignments) {
			mask = special_report(identifier, special);
		}
	}

	show_matches(identifier, mask);
	return G_SOURCE_CONTINUE;
}

static gboolean mouse_io_cb(GIOChannel *channel, GIOCondition condition, gpointer user_data) {
	return read_report(channel, condition, user_data, FALSE);
}

static gboolean keyboard_io_cb(GIOChannel *channel, GIOCondition condition, gpointer user_data) {
	return read_report(channel, condition, user_data, TRUE);
}

static void start_listener(ButtonIdentifier *identifier) {
	GError *error = NULL;
	Kova2016Profile *profile;

	if (!identifier->device) {
		gtk_label_set_text(GTK_LABEL(identifier->status), _("Connect your Kova to identify button presses."));
		return;
	}

	profile = kova2016_profile_read(identifier->device, &error);
	if (profile && profile->index < KOVA2016_PROFILE_NUM)
		load_assignments(identifier, profile->index, &error);
	g_free(profile);

	if (!identifier->assignments) {
		gtk_label_set_text(GTK_LABEL(identifier->status), error ? error->message : _("Could not read the active profile."));
		g_clear_error(&error);
		return;
	}

	identifier->mouse_source = roccat_device_hidraw_add_event_watch(identifier->device,
			KOVA2016_INTERFACE_MOUSE, mouse_io_cb, identifier, &error);
	if (!identifier->mouse_source) {
		gtk_label_set_text(GTK_LABEL(identifier->status), error ? error->message : _("Could not monitor button presses."));
		g_clear_error(&error);
		return;
	}

	identifier->keyboard_source = roccat_device_hidraw_add_event_watch(identifier->device,
			KOVA2016_INTERFACE_KEYBOARD, keyboard_io_cb, identifier, &error);
	gtk_label_set_text(GTK_LABEL(identifier->status), identifier->keyboard_source ?
			_("Press a button or turn the wheel.") : _("Press a button. Keyboard actions are unavailable."));
	g_clear_error(&error);
}

static void add_layout(ButtonIdentifier *identifier, GtkBox *content, gchar const * const names[]) {
	static guint const cells[KOVA2016_PHYSICAL_BUTTON_NUM][2] = {
		{ 1, 0 }, { 3, 0 }, { 2, 0 }, { 0, 0 }, { 0, 1 }, { 0, 2 },
		{ 4, 0 }, { 4, 1 }, { 4, 2 }, { 2, 3 }, { 2, 1 }, { 2, 2 },
	};
	GtkTable *layout = GTK_TABLE(gtk_table_new(4, 5, FALSE));
	guint i;

	gtk_table_set_row_spacings(layout, 4);
	gtk_table_set_col_spacings(layout, 4);

	for (i = 0; i < KOVA2016_PHYSICAL_BUTTON_NUM; ++i) {
		GtkWidget *tile = gtk_event_box_new();
		guint x = cells[i][0];
		guint y = cells[i][1];

		identifier->labels[i] = gtk_label_new(names[i]);
		gtk_misc_set_padding(GTK_MISC(identifier->labels[i]), 5, 4);
		gtk_container_add(GTK_CONTAINER(tile), identifier->labels[i]);
		gtk_table_attach_defaults(layout, tile, x, x + 1, y, y + 1);
	}

	gtk_box_pack_start(content, gtk_label_new(_("Front of mouse")), FALSE, FALSE, 0);
	gtk_box_pack_start(content, GTK_WIDGET(layout), TRUE, TRUE, 0);
}

guint kova2016_button_identifier_run(GtkWindow *parent, RoccatDevice *device, gchar const * const names[]) {
	ButtonIdentifier identifier = { 0 };
	GtkWidget *dialog = gtk_dialog_new_with_buttons(_("Identify buttons"), parent,
			GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_STOCK_CLOSE, GTK_RESPONSE_CLOSE, NULL);
	GtkBox *content = GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog)));

	identifier.device = device ? g_object_ref(device) : NULL;
	g_object_ref_sink(dialog);
	gtk_container_set_border_width(GTK_CONTAINER(content), 10);
	gtk_box_set_spacing(content, 8);
	identifier.status = gtk_label_new(NULL);
	gtk_label_set_line_wrap(GTK_LABEL(identifier.status), TRUE);
	gtk_box_pack_start(content, identifier.status, FALSE, FALSE, 0);
	add_layout(&identifier, content, names);
	gtk_box_pack_start(content, gtk_label_new(_("Use the layout to locate buttons with shared or silent actions.")), FALSE, FALSE, 0);

	start_listener(&identifier);
	gtk_widget_show_all(dialog);
	gtk_dialog_run(GTK_DIALOG(dialog));

	g_clear_handle_id(&identifier.mouse_source, g_source_remove);
	g_clear_handle_id(&identifier.keyboard_source, g_source_remove);
	g_free(identifier.assignments);
	g_clear_object(&identifier.device);
	gtk_widget_destroy(dialog);
	g_object_unref(dialog);
	return identifier.last_match;
}
