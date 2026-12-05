local function label(key, style, flex)
  return { type = "label", binding = key, text = "", typography = style, flex = flex or 0 }
end
local function image(key, size)
  return { type = "image", resource = key, width = size, height = size, decorative = true }
end
local function column(children, spacing, flex)
  return { type = "column", spacing = spacing or 0, flex = flex or 0, children = children }
end
local function row(children, flex)
  return { type = "row", spacing = 8, flex = flex or 0, children = children }
end
local function padded(child, amount)
  return { type = "padding", padding = amount, flex = 1, children = { child } }
end
local function current(size)
  return row({
    column({ label("location", "title_medium"), label("temperature", "headline_large"),
             label("condition", "body_medium") }, 0, 1),
    image("current", size)
  })
end
local function days()
  return column({ label("today", "body_medium"), label("tomorrow", "body_medium") })
end
local function attribution(compact)
  return { type = "link", text = compact and "Open-Meteo" or { message = "Weather data by Open-Meteo", context = "Weather attribution" },
           action = "weather.attribution" }
end
local function center(child)
  return { type = "alignment", horizontal = "center", vertical = "center", children = {child} }
end
local function hours()
  local cells = {}
  for i = 1, 3 do
    cells[i] = column({ center(label("hour" .. i, "body_small")), center(image("icon" .. i, 32)),
                        center(label("temp" .. i, "title_medium")) }, 0, 1)
  end
  return row(cells)
end
local function footer()
  return row({ label("status", "body_small"), label("updated", "body_small", 1) })
end
local function extended()
  return padded(column({
    row({ column({current(64)}, 0, 1),
          column({label("feels", "body_medium"), label("humidity", "body_medium"),
                  label("wind", "body_medium")}, 8) }),
    days(), hours(), footer(), attribution()
  }, 8), 16)
end
local function centered(child)
  return { type = "alignment", horizontal = "center", vertical = "center", flex = 1, children = { child } }
end
return {
  api_version = 1,
  root = {
    type = "responsive_view", flex = 1,
    rules = {
      { when = { min_width = 448, min_height = 320 }, view = extended() },
      { when = { min_width = 448, min_height = 184 }, view = padded(column({
          row({column({current(48)}, 0, 1), column({hours()}, 0, 1)}),
          footer(), attribution()
        }, 8), 16) },
      { when = { min_width = 272, min_height = 352 }, view = padded(column({
          current(56), hours(), days(), footer(), attribution()
        }, 8), 16) },
      { when = { min_width = 272, min_height = 224 }, view = padded(column({
          current(56), days(), footer(), attribution()
        }, 0), 16) },
      { when = { min_width = 216, min_height = 112 }, view = padded(column({
          current(48), row({label("status", "body_small", 1), attribution(true)})
        }), 8) }
    },
    default = centered(column({centered(image("current", 32)), centered(label("short_temp", "title_large")),
                               centered(label("summary", "body_small")), center({type = "label", text = "Open-Meteo", typography = "body_small"})}))
  }
}
