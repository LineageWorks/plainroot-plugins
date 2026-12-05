-- One still WebP, or the five manifest layers in a 3 by 2 texture atlas.
local function loop(t, period)
  return 1 - math.abs(2 * (t % period) / period - 1)
end

return {
  api_version = 1,
  render = function(ctx, canvas)
    local w, h = ctx.area.width, ctx.area.height
    local radius = math.min(16, w / 2, h / 2)
    local surface = ctx.theme.colors.surface
    if not ctx.images.still then
      canvas.rect(0, 0, w, h, surface, radius)
      return
    end

    local aspect = ctx.data.aspect
    local sw, sh = math.max(w, h * aspect), math.max(h, w / aspect)
    local function draw(layer, dx, dy, alpha)
      local atlas = layer ~= nil
      local cols, rows = atlas and 3 or 1, atlas and 2 or 1
      local col, row = (layer or 0) % cols, math.floor((layer or 0) / cols)
      local x, y = (w - sw) / 2 + dx, (h - sh) / 2 + dy
      local name, tint = atlas and "layers" or "still", {1, 1, 1, alpha}
      local function band(top, bottom, inset)
        local l, r = math.max(inset, x), math.min(w - inset, x + sw)
        local t, b = math.max(top, y), math.min(bottom, y + sh)
        if l >= r or t >= b then return end
        canvas.image(name, l, t, r-l, b-t, tint,
          (col+(l-x)/sw)/cols, (row+(t-y)/sh)/rows,
          (col+(r-x)/sw)/cols, (row+(b-y)/sh)/rows)
      end
      -- Texture commands support rectangular clips. Slice only the rounded ends.
      band(radius, h-radius, 0)
      for i = 0, 7 do
        local top, bottom = radius*i/8, radius*(i+1)/8
        local offset = radius-(top+bottom)/2
        local inset = radius-math.sqrt(radius*radius-offset*offset)
        band(top, bottom, inset)
        band(h-bottom, h-top, inset)
      end
    end

    if ctx.images.layers then
      -- Distances are in the source SVG's 1000-unit-wide viewBox.
      local unit, t, scene = sw / 1000, ctx.time, ctx.data.scene
      draw(0, 0, 0, 1)
      draw(1, 18*unit*loop(t, 48), 0, 1)
      draw(2, 0, 0, 1)
      draw(3, 0, 0, 1)
      if scene == "fog" then
        draw(4, 0, 0, 1-.35*loop(t, 18))
      elseif scene == "rain" or scene == "thunderstorm" or scene == "snow" then
        local drift = unit*loop(t, scene == "snow" and 5 or .8)
        draw(4, -10*drift, 25*drift, 1)
      end
    else
      draw(nil, 0, 0, 1)
    end

    -- The same theme that supplies the forecast text supplies its contrast scrim.
    local function scrim(alpha) return {surface[1], surface[2], surface[3], alpha} end
    canvas.rect(0, 0, w, h, {type="linear", points={{ctx.data.rtl and 1 or 0,0},{ctx.data.rtl and 0 or 1,.6}},
      stops={{0,scrim(.79)}, {1,scrim(.64)}}}, radius)
  end
}
