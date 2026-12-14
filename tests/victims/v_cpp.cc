/*
 * v_cpp: a C++ program keeps working: exceptions (which need the unwinder
 * to find the program's own code again), std::thread, std::mutex, strings
 * and containers on the heap.
 */
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

static std::mutex lock;
static std::map<int, std::string> seen;
static long caught, checked;
static int fails;

static void thrower() {
    for (long n = 1;; n++) {
        std::string expect = "n=" + std::to_string(n);
        try {
            std::vector<long> v(64, n);
            if (v.at(63) != n) fails++;
            throw std::runtime_error(expect);
        } catch (const std::exception &e) {
            std::lock_guard<std::mutex> guard(lock);
            if (expect != e.what()) fails++;
            seen[(int)(n % 32)] = e.what();
            caught++;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::thread t(thrower);
    for (;;) {
        {
            std::lock_guard<std::mutex> guard(lock);
            for (auto &kv : seen) { if (kv.second.compare(0, 2, "n=") != 0) fails++; checked++; }
            std::printf("v_cpp pid=%d caught=%ld checked=%ld fails=%d\n", (int)getpid(), caught, checked, fails);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}
