return {
  api_version = 1,
  root = {
    type = "padding", padding = 16,
    children = {{
      type = "column", spacing = 4,
      children = {
        { type = "label", text = "", binding = "location", typography = "title_medium" },
        { type = "label", text = "", binding = "temperature", typography = "headline_medium" },
        { type = "label", text = "", binding = "condition" },
        { type = "label", text = "", binding = "today" },
        { type = "label", text = "", binding = "tomorrow" },
        { type = "label", text = "", binding = "status", typography = "body_small" },
        { type = "button", text = { message = "Weather data by Open-Meteo", context = "Weather attribution" },
          style = "text", action = "weather.attribution" },
      },
    }},
  },
}
