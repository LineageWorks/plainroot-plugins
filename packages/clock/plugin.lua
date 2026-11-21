return {
  api_version = 1,
  id = "org.plainroot.clock",
  services = { clock = { script = "clock.service.lua" } },
  widgets = { clock = { script = "clock.widget.lua", service = "clock" } },
}
