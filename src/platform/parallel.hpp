#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

namespace venn {
// Threads persistentes para dividir laços pesados do quadro. A thread que chama também trabalha
// e só retorna quando todas as faixas terminam. Uma chamada por vez, sem aninhar.
class Workers {
public:
    explicit Workers(unsigned helpers) {
        threads.reserve(helpers);
        for (unsigned i = 0; i < helpers; ++i) threads.emplace_back([this] { serve(); });
    }
    ~Workers() {
        {
            std::scoped_lock lock(mutex);
            stopping = true;
        }
        wake.notify_all();
    }
    Workers(const Workers&) = delete;
    Workers& operator=(const Workers&) = delete;

    // body(início, fim) recebe faixas de até `grain` itens, em qualquer ordem, e não pode lançar exceção.
    template <class Body>
    void run(size_t count, size_t grain, Body&& body) {
        if (count <= grain || threads.empty()) {
            if (count) body(size_t(0), count);
            return;
        }
        using Call = std::remove_reference_t<Body>;
        {
            std::scoped_lock lock(mutex);
            job = {[](void* context, size_t begin, size_t end) noexcept { (*static_cast<Call*>(context))(begin, end); },
                   &body, count, grain};
            next.store(0, std::memory_order_relaxed);
            ++generation;
        }
        wake.notify_all();
        work(job);
        std::unique_lock lock(mutex);
        job.call = nullptr; // Quem acordar tarde não entra em um laço já encerrado.
        idle.wait(lock, [&] { return busy == 0; });
    }

private:
    struct Job {
        void (*call)(void*, size_t, size_t) noexcept {};
        void* context{};
        size_t count{}, grain{};
    };

    void work(const Job& task) {
        for (size_t begin; (begin = next.fetch_add(task.grain, std::memory_order_relaxed)) < task.count;)
            task.call(task.context, begin, std::min(begin + task.grain, task.count));
    }
    void serve() {
        std::unique_lock lock(mutex);
        for (size_t seen = 0;;) {
            wake.wait(lock, [&] { return stopping || (job.call && generation != seen); });
            if (stopping) return;
            seen = generation;
            const Job task = job;
            ++busy;
            lock.unlock();
            work(task);
            lock.lock();
            if (--busy == 0) idle.notify_one();
        }
    }

    std::mutex mutex;
    std::condition_variable wake, idle;
    std::atomic<size_t> next{};
    Job job;
    size_t generation{};
    unsigned busy{};
    bool stopping{};
    std::vector<std::jthread> threads; // Último membro: encerra antes do restante.
};

// Metade das CPUs lógicas, até seis: o restante fica para driver, áudio e leitura de texturas.
inline Workers& frameWorkers() {
    static Workers workers(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u) - 1);
    return workers;
}
}
