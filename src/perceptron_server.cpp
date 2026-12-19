#include "nn.hpp"
#include "weights.hpp"
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cstdio>

int main() {
    nn::Weights w;
    for (size_t i = 0; i < nn::W_SIZE; ++i) w[i] = nn::WEIGHTS_RAW[i];

    int s = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = INADDR_ANY;
    a.sin_port = htons(5000);
    if (bind(s, (sockaddr*)&a, sizeof(a)) < 0) { perror("bind"); return 1; }
    listen(s, 1);
    std::printf("listening on 5000...\n");
    std::fflush(stdout);

    while (true) {
        int c = accept(s, nullptr, nullptr);
        if (c < 0) continue;
        std::printf("client connected\n");
        std::fflush(stdout);

        FILE* f = fdopen(c, "r+");
        char line[128];
        while (std::fgets(line, sizeof(line), f)) {
            std::array<float, 5> t;
            if (std::sscanf(line, "%f %f %f %f %f",
                            &t[0], &t[1], &t[2], &t[3], &t[4]) == 5) {
                auto out = nn::predict(t, w);
                std::printf("T: %.1f %.1f %.1f %.1f (outdoor %.1f) -> P: %.3f %.3f %.3f %.3f\n",
                            t[0], t[1], t[2], t[3], t[4],
                            out[0], out[1], out[2], out[3]);
                std::fprintf(f, "%.4f %.4f %.4f %.4f\n",
                             out[0], out[1], out[2], out[3]);
            } else {
                std::fprintf(f, "ERR\n");
            }
            std::fflush(f);
            std::fflush(stdout);
        }
        std::fclose(f);
        std::printf("client disconnected\n");
        std::fflush(stdout);
    }
}
