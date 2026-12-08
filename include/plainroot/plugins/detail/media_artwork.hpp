/**
 * @file
 * @brief Widget-host implementation helpers for resolving media artwork.
 *
 * This detail header supports the widget host's media implementation.
 */

#pragma once

#include <gio/gio.h>
#include <plainroot/image/image.h>

namespace plainroot::media {

void load_media_artwork(const char *uri, GCancellable *cancel,
                        GAsyncReadyCallback ready, void *data);

}  // namespace plainroot::media
