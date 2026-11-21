return function(input)
  local hour = input.hour
  local meridiem = ""
  if input.time_format == "12h" then
    meridiem = hour < 12 and input.am or input.pm
    hour = (hour + 11) % 12 + 1
  end
  local time = string.format("%02d:%02d", hour, input.minute)
  if meridiem ~= "" then time = time .. " " .. meridiem end
  return { time = time }
end
