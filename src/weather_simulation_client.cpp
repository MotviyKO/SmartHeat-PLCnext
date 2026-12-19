// Базовая симуляция: время, датчики (4 комнаты + улица), батареи (4 шт),
// оркестр. Детерминированная (фиксированный seed, фиксированный порядок
// вызовов RNG).

#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

constexpr double PI = 3.14159265358979323846;

// ============================= TimeSim =============================
class TimeSim {
public:
    explicit TimeSim(int64_t start_ms = 0) : now_ms_(start_ms) {}

    void advance(int64_t dt_ms) { now_ms_ += dt_ms; }
    void jump(int64_t dt_ms)    { now_ms_ += dt_ms; }

    int64_t now_ms() const { return now_ms_; }
    double  now_hours() const {
        return static_cast<double>(now_ms_) / 3600000.0;
    }

    // Доля суток [0, 1). 0 — полночь, 0.5 — полдень.
    double day_fraction() const {
        const int64_t DAY_MS = 24LL * 3600 * 1000;
        return static_cast<double>(now_ms_ % DAY_MS)
        / static_cast<double>(DAY_MS);
    }

private:
    int64_t now_ms_;
};

// ============================= SensorSim =============================
// 5 датчиков: индексы [0..num_rooms-1] — комнаты, [num_rooms] — улица.
class SensorSim {
public:
    SensorSim(int num_rooms, double initial_outdoor = 15.0, uint32_t seed = 42)
    : num_rooms_(num_rooms),
    temps_(static_cast<size_t>(num_rooms) + 1, 20.0),
    rng_(seed)
    {
        temps_[static_cast<size_t>(num_rooms_)] = initial_outdoor;
    }

    int num_rooms() const { return num_rooms_; }

    double read(int index) const   { return temps_[static_cast<size_t>(index)]; }
    double read_room(int i) const  { return temps_[static_cast<size_t>(i)]; }
    double read_outdoor() const    { return temps_[static_cast<size_t>(num_rooms_)]; }

    // Шаг физики. dt_ms здесь не масштабирует коэффициенты — модель
    // задана «на шаг 10 минут». Если поменяешь шаг, надо пересчитать
    // 1/10, 1/50, 1/15.
    void step(int64_t dt_ms,
              const TimeSim& time,
              const std::vector<double>& heater_temps)
    {
        (void)dt_ms;
        const std::vector<double> old = temps_;

        // --- Улица: суточный цикл + шум ---
        // cos(2π·(f - 0.5)): min в полночь (5°C), max в полдень (25°C).
        const double day_frac = time.day_fraction();
        const double outdoor  = 15.0
        + 10.0 * std::cos(2.0 * PI * (day_frac - 0.5))
        + uniform(rng_, 0.5);
        temps_[static_cast<size_t>(num_rooms_)] = outdoor;

        // --- Комнаты ---
        for (int i = 0; i < num_rooms_; ++i) {
            const size_t si = static_cast<size_t>(i);
            const double ti = old[si];

            double delta = 0.0;

            // 1/10 разницы с каждой другой комнатой
            for (int j = 0; j < num_rooms_; ++j) {
                if (j == i) continue;
                delta += (1.0 / 10.0) * (old[static_cast<size_t>(j)] - ti);
            }

            // 1/50 разницы с улицей
            delta += (1.0 / 50.0) * (old[static_cast<size_t>(num_rooms_)] - ti);

            // 1/15 (T_heater - T_room)
            // T_heater = T_room + power*(90 - T_room) ⇒
            // вклад = power*(90 - T_room)/15.  При power=0 вклад 0.
            delta += (1.0 / 15.0) * (heater_temps[si] - ti);

            // Прочие факторы (солнце, ветер, дождь и т.п.)
            delta += uniform(rng_, 0.2);

            temps_[si] = ti + delta;
        }
    }

private:
    static double uniform(std::mt19937& rng, double amp) {
        std::uniform_real_distribution<double> dist(-amp, amp);
        return dist(rng);
    }

    int                 num_rooms_;
    std::vector<double> temps_;
    std::mt19937        rng_;
};

// ============================= BatterySim =============================
// Одна батарея-нагреватель на комнату. power ∈ [0, 1].
// Диапазон эффективной температуры нагревателя: [T_room, 90].
class BatterySim {
public:
    static constexpr double MAX_HEATER_TEMP = 90.0;

    explicit BatterySim(int num_rooms)
    : num_rooms_(num_rooms),
    power_(static_cast<size_t>(num_rooms), 0.0) {}

    void set_power(int i, double p) {
        power_[static_cast<size_t>(i)] = std::clamp(p, 0.0, 1.0);
    }

    double get_power(int i) const {
        return power_[static_cast<size_t>(i)];
    }

    double heater_temp(int i, double room_temp) const {
        const double p = power_[static_cast<size_t>(i)];
        return room_temp + p * (MAX_HEATER_TEMP - room_temp);
    }

private:
    int                 num_rooms_;
    std::vector<double> power_;
};

// контроллер(типо сервер)
// отправляем контроллеру 5 температур (4 комнаты и улица) одной строкой,
// в ответ приходят 4 мощности батарей
static bool ask_controller(SOCKET s, const SensorSim& sensors, BatterySim& batteries) {
    char msg[128];
    int len = std::snprintf(msg, sizeof(msg), "%.3f %.3f %.3f %.3f %.3f\n",
                            sensors.read_room(0), sensors.read_room(1),
                            sensors.read_room(2), sensors.read_room(3),
                            sensors.read_outdoor());
    if (send(s, msg, len, 0) != len) return false;

    //читаем по одному символу до конца строкии
    std::string reply;
    char c;
    while (recv(s, &c, 1, 0) > 0 && c != '\n') reply += c;

    float p[4];
    if (std::sscanf(reply.c_str(), "%f %f %f %f", &p[0], &p[1], &p[2], &p[3]) != 4)
        return false;
    for (int i = 0; i < 4; ++i) batteries.set_power(i, p[i]);
    return true;
}

// ============================= Orchestrator =============================
static void print_state(const TimeSim& time,
                        const SensorSim& sensors,
                        const BatterySim& batteries)
{
    std::printf("  t = %6.2f h  (day_frac = %.3f)\n",
                time.now_hours(), time.day_fraction());
    for (int i = 0; i < sensors.num_rooms(); ++i) {
        const double room = sensors.read_room(i);
        const double p    = batteries.get_power(i);
        const double h    = batteries.heater_temp(i, room);
        std::printf("  room %d: T = %6.2f°C | power = %.2f | heater = %6.2f°C\n",
                    i, room, p, h);
    }
    std::printf("  outdoor: T = %6.2f°C\n", sensors.read_outdoor());
}

//чтобы окно не закрывалось сразу
static void wait_enter() {
    std::printf("\nNazhmite Enter dlya vyhoda...");
    std::getchar();
}

int main() {

    SetConsoleOutputCP(CP_UTF8);

    const int     NUM_ROOMS = 4;
    const int64_t STEP_MS   = 10LL * 60 * 1000; // 10 минут
    const int     NUM_STEPS = 144;              // 24 часа

    TimeSim    time(0);
    SensorSim  sensors(NUM_ROOMS, /*initial_outdoor=*/15.0, /*seed=*/42);
    BatterySim batteries(NUM_ROOMS);

    //подключаемся к контроллеру (порт 5000)
    //мощности батарей считает контролер
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET sock = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(5000);
    inet_pton(AF_INET, "192.168.1.2", &addr.sin_addr);
    if (connect(sock, (sockaddr*)&addr, sizeof(addr)) != 0) {
        std::printf("Ne udalos podklyuchitsya k kontrolleru, oshibka %d\n", WSAGetLastError());
        wait_enter();
        return 1;
    }

    std::printf("=== Initial state ===\n");
    print_state(time, sensors, batteries);

    for (int step = 1; step <= NUM_STEPS; ++step) {
        time.advance(STEP_MS);

        //спрашиваем контроллер:какую мощность поставить батареям
        if (!ask_controller(sock, sensors, batteries)) {
            std::printf("Kontroller ne otvechaet\n");
            break;
        }

        // Посчитать эффективные температуры нагревателей до шага физики
        std::vector<double> heater_temps(static_cast<size_t>(NUM_ROOMS));
        for (int i = 0; i < NUM_ROOMS; ++i) {
            heater_temps[static_cast<size_t>(i)] =
            batteries.heater_temp(i, sensors.read_room(i));
        }

        sensors.step(STEP_MS, time, heater_temps);

        // Вывод раз в час (каждые 6 шагов) и на последнем шаге
        if (step % 6 == 0 || step == NUM_STEPS) {
            std::printf("\n=== Step %d (t = %.2f h) ===\n",
                        step, time.now_hours());
            print_state(time, sensors, batteries);
        }
    }

    closesocket(sock);
    WSACleanup();

    wait_enter();
    
    return 0;
}
