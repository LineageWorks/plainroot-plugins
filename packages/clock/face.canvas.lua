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
    if alpha > 0 then
      canvas.rect(0, 0, w, h, {bg[1], bg[2], bg[3], bg[4] * alpha})
    end

    local minutes = ctx.data.minutes
    if minutes < 0 then return end
    local r, cx, cy = math.min(w, h) * 0.45, w / 2, h / 2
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
