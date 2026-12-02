#pragma once
// Included inside game_host.cpp's anonymous namespace.
majiro::psp_host::VirtualTimer psp_virtual_timer;
int psp_vtimer(lua_State* state) {
    const auto action = argument(state, 1);
    // This is elapsed real target time in microseconds. A VTimer offset is
    // explicitly reset by source4DF24; no display timestamp supplies its value.
    const std::uint64_t now = SDL_GetTicksNS() / 1000;
    if (action == "create") {
        lua_pushinteger(state, psp_virtual_timer.create(now)); return 1;
    }
    if (action == "rtc") {
        timespec instant{};
        need(clock_gettime(CLOCK_REALTIME, &instant) == 0, "local realtime clock unavailable");
        tm local{};
        need(localtime_r(&instant.tv_sec, &local) != nullptr, "local realtime conversion failed");
        lua_newtable(state);
        const int values[] = {local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
            local.tm_hour, local.tm_min, local.tm_sec, int(instant.tv_nsec / 1000)};
        const char* names[] = {"year", "month", "day", "hour", "minute", "second", "microsecond"};
        for (int n = 0; n < 7; ++n) number_field(state, names[n], values[n]);
        return 1;
    }
    const auto generation = std::uint32_t(psp_movie_integer(state, 2, 1));
    if (action == "capture") {
        const auto value = psp_virtual_timer.read(generation, now);
        lua_newtable(state);
        number_field(state, "generation", generation);
        number_field(state, "low", static_cast<std::int32_t>(value));
        number_field(state, "high", static_cast<std::int32_t>(value >> 32));
        number_field(state, "running", psp_virtual_timer.running(generation) ? 1 : 0);
        return 1;
    }
    if (action == "start") psp_virtual_timer.start(generation, now);
    else if (action == "stop") psp_virtual_timer.stop(generation, now);
    else if (action == "set") {
        const auto low = std::uint32_t(psp_movie_integer(state, 3));
        const auto high = std::uint32_t(psp_movie_integer(state, 4));
        psp_virtual_timer.set(generation, now, (std::uint64_t(high) << 32) | low);
    } else if (action == "delete") psp_virtual_timer.erase(generation);
    else throw std::runtime_error("unknown PSP virtual timer operation: " + action);
    lua_pushinteger(state, 0); return 1;
}
void psp_vtimer_clear() { psp_virtual_timer.clear(); }
