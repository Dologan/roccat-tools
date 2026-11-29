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

#ifndef __ROCCAT_KOVA2016_BUTTON_IDENTIFIER_H__
#define __ROCCAT_KOVA2016_BUTTON_IDENTIFIER_H__

#include "roccat_device.h"
#include <gtk/gtk.h>

G_BEGIN_DECLS

guint kova2016_button_identifier_run(GtkWindow *parent, RoccatDevice *device, gchar const * const names[]);
void kova2016_button_identifier_highlight(GtkWidget *label, gboolean highlighted);

G_END_DECLS

#endif
