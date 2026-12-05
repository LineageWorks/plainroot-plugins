#include <plainroot/plugins/detail/media_artwork.hpp>

#include <curl/curl.h>
#include <plainroot/core/stream.h>

#include <array>
#include <memory>
#include <optional>
#include <string_view>

namespace plainroot::media {
namespace {
constexpr size_t max_artwork_bytes = 8 * 1024 * 1024;

std::optional<plainroot_image_format_v1> artwork_format(const GByteArray &bytes) {
  const std::string_view data(reinterpret_cast<const char *>(bytes.data), bytes.len);
  if (data.starts_with("\x89PNG\r\n\x1a\n")) return PLAINROOT_IMAGE_FORMAT_PNG;
  if (data.starts_with("\xff\xd8\xff")) return PLAINROOT_IMAGE_FORMAT_JPEG;
  if (data.starts_with("GIF87a") || data.starts_with("GIF89a")) return PLAINROOT_IMAGE_FORMAT_GIF;
  if (data.size() >= 12 && data.starts_with("RIFF") && data.substr(8, 4) == "WEBP")
    return PLAINROOT_IMAGE_FORMAT_WEBP;
  return {};
}

bool read_file(const char *uri, GByteArray *bytes, GCancellable *cancel) {
  g_autoptr(GFile) file = g_file_new_for_uri(uri);
  if (!g_file_is_native(file) || g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, cancel) != G_FILE_TYPE_REGULAR)
    return false;
  g_autoptr(GFileInputStream) stream = g_file_read(file, cancel, nullptr);
  if (!stream) return false;
  std::array<guint8, 16 * 1024> buffer;
  while (true) {
    const auto count = g_input_stream_read(G_INPUT_STREAM(stream), buffer.data(), buffer.size(), cancel, nullptr);
    if (count <= 0) return count == 0;
    if (static_cast<size_t>(count) > max_artwork_bytes - bytes->len) return false;
    g_byte_array_append(bytes, buffer.data(), count);
  }
}

bool download(const char *uri, GByteArray *bytes, GCancellable *cancel) {
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (initialized != CURLE_OK) return false;
  const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
  if (!curl) return false;
  curl_easy_setopt(curl.get(), CURLOPT_URL, uri);
  curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 3L);
  curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 7000L);
  curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, cancel);
  curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION,
      +[](void *data, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
        return g_cancellable_is_cancelled(G_CANCELLABLE(data));
      });
  curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, bytes);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION,
      +[](char *buffer, size_t size, size_t count, void *data) -> size_t {
        auto *output = static_cast<GByteArray *>(data);
        const size_t length = size * count;
        if (length > max_artwork_bytes - output->len) return 0;
        g_byte_array_append(output, reinterpret_cast<const guint8 *>(buffer), length);
        return length;
      });
  return curl_easy_perform(curl.get()) == CURLE_OK;
}
}  // namespace

void load_media_artwork(const char *uri, GCancellable *cancel, GAsyncReadyCallback ready, void *data) {
  g_autoptr(GTask) task = g_task_new(nullptr, cancel, ready, data);
  g_task_set_task_data(task, g_strdup(uri), g_free);
  g_task_run_in_thread(task, [](GTask *task, gpointer, gpointer data, GCancellable *cancel) {
    const char *uri = static_cast<const char *>(data);
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    const bool loaded = g_str_has_prefix(uri, "file:") ? read_file(uri, bytes, cancel)
        : g_str_has_prefix(uri, "https:") && download(uri, bytes, cancel);
    plainroot_image *image = nullptr;
    plainroot_core_stream_reader *reader = nullptr;
    const auto format = loaded && bytes->len ? artwork_format(*bytes) : std::nullopt;
    if (format && !g_cancellable_is_cancelled(cancel) &&
        plainroot_core_stream_reader_open_memory_v1(bytes->data, bytes->len, &reader) == PLAINROOT_CORE_STREAM_OK) {
      (void)plainroot_image_load_seekable_reader_v1(reader, *format, &image, nullptr, 0);
      plainroot_core_stream_reader_release_v1(reader);
    }
    g_task_return_pointer(task, image, [](void *data) {
      plainroot_image_destroy(static_cast<plainroot_image *>(data));
    });
  });
}
}  // namespace plainroot::media
