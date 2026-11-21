return {
  api_version = 1,
  root = {
    type = "padding", padding = 16,
    children = {{
      type = "column", spacing = 4,
      children = {
        { type = "label", text = { message = "Clock", context = "Desktop widget" },
          typography = "title_small" },
        { type = "label", text = "", binding = "time", typography = "headline_large" },
      },
    }},
  },
}
