return {
  api_version = 1,
  id = "org.plainroot.weather",
  services = {
    weather = { script = "weather.service.lua", capabilities = { "http.request", "db.forecast" } },
  },
  widgets = { forecast = { script = "forecast.widget.lua", service = "weather" } },
  databases = { forecast = { engine = "sqlite" } },
}
