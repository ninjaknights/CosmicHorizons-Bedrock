#include "integration/minecraft/FlightLog.h"

#include "ll/api/mod/NativeMod.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>

namespace cosmos {
namespace {
constexpr std::size_t largest = 40'000'000; // Bytes: a few hours of flying.
}

void logFlight(std::string const& row) {
    static std::mutex mutex;
    static std::ofstream out;
    static bool opened = false;
    static std::size_t written = 0;
    static const auto started = std::chrono::steady_clock::now();
    static auto flushed = started;
    std::scoped_lock lock(mutex);
    if (!opened) {
        opened = true;
        std::error_code ignored;
        const auto folder = ll::mod::NativeMod::current()->getDataDir();
        std::filesystem::create_directories(folder, ignored);
        std::filesystem::rename(folder / "flight.csv", folder / "flight-last.csv", ignored);
        out.open(folder / "flight.csv", std::ios::trunc);
        out << "S,ms,tick,ship,dimension,piloted,keys,stickRoll,stickPitch,x,y,z,vx,vy,vz,aheadX,aheadY,aheadZ,upX,upY,upZ,landing,engaged,locked,planet,strayed,pilotX,pilotY,pilotZ\n"
               "C,ms,frames,longestFrame,ship,clockBehind,x,y,z,aheadX,aheadY,aheadZ,targetX,targetY,targetZ,entityX,entityY,entityZ,viewYaw,viewPitch,turnYaw,turnPitch,directMouse,perspective,camera,frustum,world,culler\n"
               "E,ms,what\n";
    }
    if (!out || written > largest) return;
    const auto now = std::chrono::steady_clock::now();
    const auto line = row.substr(0, 1) + "," + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count()) + row.substr(1) + "\n";
    out << line;
    written += line.size();
    if (now - flushed > std::chrono::seconds(1)) out.flush(), flushed = now;
}
}
