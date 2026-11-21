-- Host data shape: data.bars = { 0.0, ... 1.0 }, one level per bar.
return {
  api_version = 1,
  -- Maximum requested bars; the widget setting selects the actual count.
  bar_count = 1024,
  render = function(ctx, canvas)
    local width = math.max(0, ctx.area.width or 0)
    local height = math.max(0, ctx.area.height or 0)
    local bars = ctx.data.bars or {}
    local source_count = #bars
    if width <= 0 or height <= 0 or source_count == 0 then
      return
    end

    -- Use a whole-pixel layout so adjacent rectangles rasterize with uniform
    -- gaps instead of alternating as fractional coordinates round differently.
    local layout_width = math.max(1, math.floor(width))
    -- Keep enough room for a visible bar and gap on narrow displays.
    local count = math.min(source_count,
                           math.max(1, math.floor(layout_width / 5)))
    local slot_width = layout_width / count
    local requested_gap = math.max(0, ctx.data.gap or 4)
    local gap = math.floor(math.min(requested_gap, slot_width * 0.22, 3))
    local corner_radius = math.max(0, ctx.data.corner_radius or 6)
    local bar_width = math.max(1, math.floor(
      (layout_width - gap * (count - 1)) / count))
    local used_width = bar_width * count + gap * (count - 1)
    local start_x = math.floor((layout_width - used_width) * 0.5)
    local color = ctx.theme.colors.primary
    for index = 1, count do
      -- Pool adjacent bins when the source has finer resolution than the
      -- display. Taking the peak keeps narrow frequency spikes visible.
      local first = math.floor((index - 1) * source_count / count) + 1
      local last = math.max(first, math.floor(index * source_count / count))
      local level = 0
      for source_index = first, last do
        level = math.max(level, bars[source_index] or 0)
      end
      local bounded = math.max(0, math.min(1, level))
      local bar_height = math.min(height, math.max(math.min(2, height),
                                                   bounded * height * 0.82))
      local x = start_x + (index - 1) * (bar_width + gap)
      local radius = math.min(corner_radius, bar_width * 0.5,
                              bar_height * 0.5, math.min(width, height) * 0.04)
      canvas.rect(x, height - bar_height, bar_width, bar_height, color,
                  radius)
    end
  end,
}
