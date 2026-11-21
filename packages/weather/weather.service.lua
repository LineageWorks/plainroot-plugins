return function(input)
  local result = {
    location = input.location,
    temperature = "",
    condition = "",
    today = "",
    tomorrow = "",
    status = input.status,
  }
  if input.temperature == nil then return result end
  result.temperature = string.format("%.0f °C", input.temperature)
  result.condition = input.condition
  result.today = input.today
  result.tomorrow = input.tomorrow
  return result
end
