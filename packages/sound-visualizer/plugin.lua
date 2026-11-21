return {
  api_version = 1,
  id = "org.plainroot.sound-visualizer",
  services = {
    audio = { script = "audio.service.lua", capabilities = { "audio.capture" } },
  },
  widgets = { bars = { script = "bars.widget.lua", service = "audio" } },
}
