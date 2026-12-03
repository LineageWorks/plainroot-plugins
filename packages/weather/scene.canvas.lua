-- Static, resolution-independent landscape. Keep the sky clear behind type.
return {
  api_version = 1,
  render = function(ctx, canvas)
    local w, h = ctx.area.width, ctx.area.height
    local r = math.min(16, w / 4, h / 4)
    local base = ctx.theme.colors.surface
    local dark = base[1]*.213 + base[2]*.715 + base[3]*.072 < .5
    local brand = dark and {.063,.141,.239} or {.929,.957,.988}
    local surface = {base[1]*.4+brand[1]*.6,base[2]*.4+brand[2]*.6,base[3]*.4+brand[3]*.6}
    local palettes = {
      neutral = {0.09, 0.55, 0.94}, day = {0.09, 0.55, 0.94},
      night = {0.28, 0.32, 0.75}, sunrise = {1, 0.71, 0.26}, sunset = {0.93, 0.45, 0.48},
      cloud = {0.42, 0.55, 0.68}, rain = {0.14, 0.48, 0.62}, storm = {0.48, 0.39, 0.70},
      snow = {0.64, 0.82, 0.96}, fog = {0.58, 0.65, 0.69}
    }
    local scene = ctx.data.scene
    local accent = palettes[scene] or palettes.neutral
    local function tone(t)
      return {surface[1]*(1-t)+accent[1]*t, surface[2]*(1-t)+accent[2]*t,
              surface[3]*(1-t)+accent[3]*t, 1}
    end
    canvas.rect(0, 0, w, h, {type="linear", points={{0,0},{0.9,1}},
      stops={{0, tone(0.06)}, {0.72, tone(0.16)}, {1, tone(0.32)}}}, r)
    if w < 200 or h < 110 then return end
    local tall = h > w
    if scene == "night" then
      for i = 1, 12 do
        canvas.circle(w*(0.42+((i*37)%55)/100), h*(0.08+((i*19)%30)/100), 1, tone(0.48))
      end
    elseif scene == "sunrise" or scene == "sunset" then
      canvas.circle(w*0.79, h*0.78, math.min(24,h*0.09), tone(0.58))
    end
    local function ridge(points, color)
      local edge = h-r
      local path = {{type="move",x=0,y=edge}}
      for i=1,#points,2 do
        path[#path+1] = {type="line",x=w*points[i],y=edge-h*points[i+1]}
      end
      path[#path+1]={type="line",x=w,y=edge}
      path[#path+1]={type="quadratic",cx=w,cy=h,x=w-r,y=h}
      path[#path+1]={type="line",x=r,y=h}
      path[#path+1]={type="quadratic",cx=0,cy=h,x=0,y=edge}
      path[#path+1]={type="close"}
      canvas.path(path,{fill=color})
    end
    ridge({0,.04,.15,.09,.28,.05,.47,tall and .18 or .11,.57,.07,.8,.16,.94,.09,1,.11},tone(dark and .40 or .43))
    ridge({0,.08,.2,.03,.39,.055,.55,.015,.72,.06,.86,.045,1,.085},tone(dark and .23 or .55))
    -- Small groups of firs sit on the near ridge, clear of the reading area.
    local edge = h-r
    for i=1,(tall and 7 or 11) do
      local x=w*(.65 + i*(tall and .043 or .028))
      local y=edge-h*(.023+.052*(x/w-.65)/.35)
      local tree=math.min(h*.10,27)*(.42+((i*7)%11)/17)
      local ink=tone(dark and .19 or .64)
      for tier=1,3 do
        local top=y-tree+(tier-1)*tree*.20
        local half=tree*(.07+tier*.048)
        canvas.polygon({{x,top},{x+half,top+tree*.49},{x-half,top+tree*.49}},ink)
      end
    end
    if scene == "snow" or scene == "rain" or scene == "storm" or scene == "fog" then
      for i=1,12 do
        local x,y = w*(0.55+((i*13)%40)/100),h*(0.48+((i*17)%32)/100)
        if scene == "snow" then canvas.circle(x,y,1.6,tone(.55))
        elseif scene == "fog" then canvas.line(x,y,math.min(w-2,x+22),y,tone(.26),1.5)
        else canvas.line(x,y,x-3,y+6,tone(.38),1) end
      end
    end
  end,
}
