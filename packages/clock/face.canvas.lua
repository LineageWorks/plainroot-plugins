-- The shared clock timer supplies local minutes since midnight for the analog face.
return {
  api_version = 1,
  render = function(ctx, canvas)
    local w, h = ctx.area.width, ctx.area.height
    local rgb, alpha = ctx.data.rgb, ctx.data.opacity
    local bg = ctx.theme.colors.surface
    if rgb >= 0 then
      bg = {((rgb >> 16) & 255) / 255, ((rgb >> 8) & 255) / 255, (rgb & 255) / 255, 1}
    end
    if alpha > 0 and ctx.images.backdrop then
      -- Cover the clock without stretching the 4:3 landscape.
      local u = math.min(1, w / math.max(1,h) * .75)
      local v = math.min(1, h / math.max(1,w) * 4/3)
      local scrim = .58 * alpha
      -- Alpha compositing both layers must yield the selected background opacity.
      canvas.image("backdrop", 0, 0, w, h, {1,1,1,(alpha-scrim)/(1-scrim)},
                   (1-u)/2, (1-v)/2, (1+u)/2, (1+v)/2)
      canvas.rect(0, 0, w, h, {bg[1], bg[2], bg[3], scrim})
    elseif alpha > 0 then
      canvas.rect(0, 0, w, h, {bg[1], bg[2], bg[3], bg[4] * alpha})
    end

    local minutes = ctx.data.minutes
    if minutes < 0 then
      local digits = ctx.data.digits
      local strip = ctx.images.neon and "neon" or "segments"
      if digits == "" or not ctx.images[strip] then return end
      local available = math.max(1, h - (ctx.data.period > 0 and 28 or 0))
      local height = math.min(available*.78, w*.90 / (#digits*.52))
      local width, pitch = height*.48, height*.52
      local left, y = (w-(#digits-1)*pitch-width)/2, (available-height)/2
      if strip == "neon" then
        canvas.rect(left-2, y-2, (#digits-1)*pitch+width+4, height+4, {.04,.09,.15,1}, 3)
      end
      for i=1,#digits do
        local glyph = digits:sub(i,i)
        local index = glyph == ":" and 10 or tonumber(glyph)
        canvas.image(strip, left+(i-1)*pitch, y, width, height, index/11, 0, (index+1)/11, 1)
      end
      return
    end
    local r, cx, cy = math.min(w, h) * 0.45, w / 2, h / 2
    if ctx.images.dial and ctx.images.hour and ctx.images.minute and ctx.images.cap then
      canvas.image("dial", cx-r, cy-r, r*2, r*2)
      local function hand(name, turn)
        local angle = turn*2*math.pi
        local c, s = math.cos(angle), math.sin(angle)
        canvas.push_transform(c, s, -s, c, cx-c*cx+s*cy, cy-s*cx-c*cy)
        canvas.image(name, cx-r, cy-r, r*2, r*2)
        canvas.pop_transform()
      end
      hand("hour", minutes/720)
      hand("minute", minutes/60)
      if ctx.images.second then hand("second", minutes % 1) end
      canvas.image("cap", cx-r, cy-r, r*2, r*2)
      return
    end
    local ink = ctx.data.ink
    local function radial(turn, start, finish, width)
      local a = turn * 2 * math.pi
      local dx, dy = math.sin(a) * r, -math.cos(a) * r
      canvas.line(cx + dx * start, cy + dy * start, cx + dx * finish, cy + dy * finish, ink, width)
    end
    for i = 0, 11 do
      radial(i / 12, i % 3 == 0 and 0.78 or 0.89, 1, math.max(1, r * 0.05))
    end
    radial(minutes / 720, -0.08, 0.53, math.max(2, r * 0.09))
    radial(minutes / 60, -0.12, 0.74, math.max(1.5, r * 0.055))
    canvas.circle(cx, cy, math.max(2, r * 0.068), ink)
  end,
}
