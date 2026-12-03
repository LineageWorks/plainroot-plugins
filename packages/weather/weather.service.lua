return function(input)
  input.temperature = input.temperature_display
  input.temperature_display = nil
  return input
end
