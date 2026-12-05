#include "service.hpp"

#include <lua.hpp>

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace plainroot::plugins::desktop {
namespace {

struct Allocation {
  std::size_t used = 0;
};

void* allocate(void* data, void* ptr, std::size_t old_size, std::size_t new_size) {
  auto& used = static_cast<Allocation*>(data)->used;
  if (ptr == nullptr) old_size = 0;
  if (new_size == 0) {
    std::free(ptr);
    used -= old_size;
    return nullptr;
  }
  if (new_size > 2 * 1024 * 1024 - (used - old_size)) return nullptr;
  auto* result = std::realloc(ptr, new_size);
  if (result != nullptr) used = used - old_size + new_size;
  return result;
}

void limit(lua_State* lua, lua_Debug*) {
  luaL_error(lua, "service exceeded its instruction limit");
}

int open_string(lua_State* lua) {
  luaL_requiref(lua, LUA_STRLIBNAME, luaopen_string, 1);
  return 0;
}

void checked_call(lua_State* lua, int args, int results) {
  if (lua_pcall(lua, args, results, 0) != LUA_OK) {
    const auto* message = lua_tostring(lua, -1);
    throw std::runtime_error(message ? message : "Lua service failed");
  }
}

int call_service(lua_State* lua) {
  const auto& inputs = *static_cast<const Inputs*>(lua_touserdata(lua, 2));
  lua_pushvalue(lua, 1);
  lua_createtable(lua, 0, static_cast<int>(inputs.size()));
  for (const auto& [key, value] : inputs) {
    std::visit([&](const auto& v) {
      using T = std::remove_cvref_t<decltype(v)>;
      if constexpr (std::is_same_v<T, std::string>) lua_pushlstring(lua, v.data(), v.size());
      else if constexpr (std::is_same_v<T, int>) lua_pushinteger(lua, v);
      else lua_pushnumber(lua, v);
    }, value);
    lua_setfield(lua, -2, key.c_str());
  }
  lua_call(lua, 1, 1);
  return 1;
}
}

Bindings evaluate_service(const std::filesystem::path& script, const Inputs& inputs) {
  if (std::filesystem::file_size(script) > 65536)
    throw std::runtime_error("Lua service source exceeds its size limit");
  Allocation allocation;
#if LUA_VERSION_NUM >= 505
  auto* lua = lua_newstate(allocate, &allocation, luaL_makeseed(nullptr));
#else
  auto* lua = lua_newstate(allocate, &allocation);
#endif
  std::unique_ptr<lua_State, decltype(&lua_close)> state(lua, lua_close);
  if (!state) throw std::runtime_error("unable to allocate Lua service state");
  lua_pushcfunction(lua, open_string);
  checked_call(lua, 0, 0);
  lua_sethook(lua, limit, LUA_MASKCOUNT, 100000);
  if (luaL_loadfilex(lua, script.c_str(), "t") != LUA_OK) {
    const auto* message = lua_tostring(lua, -1);
    throw std::runtime_error(message ? message : "unable to load Lua service");
  }
  checked_call(lua, 0, 1);
  if (!lua_isfunction(lua, -1)) throw std::runtime_error("Lua service must return a function");
  lua_pushcfunction(lua, call_service);
  lua_insert(lua, -2);
  lua_pushlightuserdata(lua, const_cast<Inputs*>(&inputs));
  checked_call(lua, 2, 1);
  if (!lua_istable(lua, -1)) throw std::runtime_error("Lua service must return a state table");
  Bindings bindings;
  lua_pushnil(lua);
  while (lua_next(lua, -2) != 0) {
    if (lua_type(lua, -2) != LUA_TSTRING || lua_type(lua, -1) != LUA_TSTRING ||
        bindings.size() >= 32)
      throw std::runtime_error("invalid Lua service state");
    size_t key_size{}, value_size{};
    const auto* key = lua_tolstring(lua, -2, &key_size);
    const auto* value = lua_tolstring(lua, -1, &value_size);
    if (key_size == 0 || key_size > 64 || value_size > 1024)
      throw std::runtime_error("Lua service binding exceeds its size limit");
    bindings.emplace(std::string(key, key_size), std::string(value, value_size));
    lua_pop(lua, 1);
  }
  return bindings;
}
}
