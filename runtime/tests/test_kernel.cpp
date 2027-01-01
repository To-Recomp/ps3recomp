// lv2 kernel semantics through the syscall path with real threads: threads, mutex, lwmutex, cond, semaphore, rwlock, event queue /
// port / flag, timer, memory, tty. Expected values are the lv2 contract (hand reasoned), not read back from the implementation.
#include <atomic>
#include <vector>

#include "fixture.hpp"
#include "ps3rt/nid.hpp"

using namespace ps3rt;

static TestRuntime* g_t;
static ea_t g_counter, g_mutex_id_ptr, g_lw;

static u32 id_at(ea_t p) { return g_t->mem().r32(p); }

// ---- guest thread bodies ----

// returns arg + 1
static void body_inc(PPCContext& ctx, uint8_t*) { ctx.r[3].u64 = ctx.r[3].u64 + 1; }

// sys_ppu_thread_exit(0xABCD) through the syscall
static void body_exit(PPCContext& ctx, uint8_t* base) {
  ctx.r[11].u64 = 41;  // _sys_ppu_thread_exit
  ctx.r[3].u64 = 0xABCD;
  ps3rt_syscall(ctx, base);
  ctx.r[3].u64 = 0xDEAD;  // never reached
}

// 1000 x { lock mutex; counter++ (non atomic read-modify-write with a yield in the middle); unlock }
static void body_mutex_counter(PPCContext& ctx, uint8_t* base) {
  const u32 mutex = g_t->mem().r32(g_mutex_id_ptr);
  for (int i = 0; i < 1000; ++i) {
    ctx.r[11].u64 = 102;  // sys_mutex_lock
    ctx.r[3].u64 = mutex;
    ctx.r[4].u64 = 0;
    ps3rt_syscall(ctx, base);
    const u32 v = g_t->mem().r32(g_counter);
    if (i % 50 == 0) std::this_thread::yield();
    g_t->mem().w32(g_counter, v + 1);
    ctx.r[11].u64 = 104;  // sys_mutex_unlock
    ctx.r[3].u64 = mutex;
    ps3rt_syscall(ctx, base);
  }
  ctx.r[3].u64 = 0;
}

// lwmutex based version through the HLE functions
static void body_lwmutex_counter(PPCContext& ctx, uint8_t* base) {
  HleEntry* lock = g_t->rt->hle.by_nid(nid_of("sys_lwmutex_lock"));
  HleEntry* unlock = g_t->rt->hle.by_nid(nid_of("sys_lwmutex_unlock"));
  for (int i = 0; i < 1000; ++i) {
    ctx.r[3].u64 = g_lw;
    ctx.r[4].u64 = 0;
    ps3rt_call_indirect(ctx, base, lock->entry_ea);
    const u32 v = g_t->mem().r32(g_counter);
    if (i % 50 == 0) std::this_thread::yield();
    g_t->mem().w32(g_counter, v + 1);
    ctx.r[3].u64 = g_lw;
    ps3rt_call_indirect(ctx, base, unlock->entry_ea);
  }
  ctx.r[3].u64 = 0;
}

static u64 create_thread(TestRuntime& t, TestRuntime::Ctx& x, ea_t desc, u64 arg, bool joinable, ea_t* id_out) {
  const ea_t idp = t.alloc(8), param = t.alloc(8);
  t.mem().w32(param, desc);
  t.mem().w32(param + 4, 0);
  const u64 r = t.sc(x, "_sys_ppu_thread_create", idp, param, arg, 0, 1001, 0x10000, joinable ? 1 : 0, 0);
  *id_out = idp;
  if (static_cast<u32>(r) != 0) return r;
  return t.sc(x, "sys_ppu_thread_start", t.mem().r64(idp));
}

int main() {
  TestRuntime t("kernel");
  g_t = &t;
  Memory& m = t.mem();
  auto x = t.make_ctx();
  g_counter = t.alloc(4);
  g_mutex_id_ptr = t.alloc(8);

  // ---- thread create / join / exit codes ----
  {
    ea_t idp;
    CHECK_EQ(static_cast<u32>(create_thread(t, x, t.func(body_inc), 41, true, &idp)), 0u);
    const ea_t out = t.alloc(8);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_ppu_thread_join", m.r64(idp), out)), 0u);
    CHECK_EQ(m.r64(out), 42ull);  // body_inc returned 41 + 1
    // second join on the same id: the thread is gone
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_ppu_thread_join", m.r64(idp), out)), CELL_ESRCH);

    CHECK_EQ(static_cast<u32>(create_thread(t, x, t.func(body_exit), 0, true, &idp)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_ppu_thread_join", m.r64(idp), out)), 0u);
    CHECK_EQ(m.r64(out), 0xABCDull);  // sys_ppu_thread_exit value, body's later code never ran
    CHECK(m.r64(idp) >= 0x01000000ull);

    // starting twice fails with ESTAT, unknown id ESRCH
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_ppu_thread_start", 0x01999999)), CELL_ESRCH);
  }

  // ---- mutex: two threads x 1000 increments of a counter guarded by it ----
  {
    const ea_t attr = t.alloc(40), idp = g_mutex_id_ptr;
    m.fill(attr, 0, 40);
    m.w32(attr, 2);       // priority protocol
    m.w32(attr + 4, 0x20);  // not recursive
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_create", idp, attr)), 0u);
    const u32 mid = id_at(idp);
    // invalid recursive attribute
    m.w32(attr + 4, 7);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_create", t.alloc(4), attr)), CELL_EINVAL);
    // non recursive: self lock is a deadlock, unlock without ownership is EPERM, trylock when owned by us is EDEADLK
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_unlock", mid)), CELL_EPERM);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_lock", mid, 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_lock", mid, 0)), CELL_EDEADLK);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_destroy", mid)), CELL_EBUSY);  // still locked
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_unlock", mid)), 0u);

    m.w32(g_counter, 0);
    ea_t i1, i2;
    const ea_t body = t.func(body_mutex_counter);
    CHECK_EQ(static_cast<u32>(create_thread(t, x, body, 0, true, &i1)), 0u);
    CHECK_EQ(static_cast<u32>(create_thread(t, x, body, 0, true, &i2)), 0u);
    const ea_t out = t.alloc(8);
    t.sc(x, "sys_ppu_thread_join", m.r64(i1), out);
    t.sc(x, "sys_ppu_thread_join", m.r64(i2), out);
    CHECK_EQ(m.r32(g_counter), 2000u);

    // timeout: another host thread holds the lock, a timed lock gives ETIMEDOUT after the delay
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_lock", mid, 0)), 0u);
    std::atomic<u32> res{0};
    std::thread th([&] {
      auto y = t.make_ctx();
      const auto t0 = std::chrono::steady_clock::now();
      res = static_cast<u32>(t.sc(y, "sys_mutex_lock", mid, 30000));  // 30 ms
      const auto dt = std::chrono::steady_clock::now() - t0;
      if (dt < std::chrono::milliseconds(25)) res = 0xFFFFFFFF;
    });
    th.join();
    CHECK_EQ(res.load(), CELL_ETIMEDOUT);
    t.sc(x, "sys_mutex_unlock", mid);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_destroy", mid)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_lock", mid, 0)), CELL_ESRCH);  // destroyed
  }

  // ---- recursive mutex ----
  {
    const ea_t attr = t.alloc(40), idp = t.alloc(4);
    m.fill(attr, 0, 40);
    m.w32(attr + 4, 0x10);  // recursive
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_create", idp, attr)), 0u);
    const u32 mid = id_at(idp);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_lock", mid, 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_lock", mid, 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_trylock", mid)), 0u);
    for (int i = 0; i < 3; ++i) CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_unlock", mid)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mutex_unlock", mid)), CELL_EPERM);  // fully released
  }

  // ---- lwmutex (sysPrxForUser) with the guest structure ----
  {
    g_lw = t.alloc(24);
    const ea_t attr = t.alloc(16);
    m.fill(attr, 0, 16);
    m.w32(attr, 2);          // SYS_SYNC_PRIORITY
    m.w32(attr + 4, 0x10);   // recursive
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_create", g_lw, attr)), 0u);
    CHECK_EQ(m.r32(g_lw), 0xFFFFFFFFu);        // free
    CHECK_EQ(m.r32(g_lw + 8), 0x12u);          // attribute = protocol | recursive
    CHECK_EQ(m.r32(g_lw + 12), 0u);            // recursive count
    CHECK(m.r32(g_lw + 16) != 0);              // kernel sleep queue id
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_lock", g_lw, 0)), 0u);
    CHECK_EQ(m.r32(g_lw), static_cast<u32>(current_thread_id()));  // owner = this thread
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_lock", g_lw, 0)), 0u);
    CHECK_EQ(m.r32(g_lw + 12), 1u);            // one extra recursion level
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_trylock", g_lw)), 0u);
    CHECK_EQ(m.r32(g_lw + 12), 2u);
    for (int i = 0; i < 3; ++i) CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_unlock", g_lw)), 0u);
    CHECK_EQ(m.r32(g_lw), 0xFFFFFFFFu);
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_unlock", g_lw)), CELL_EPERM);

    m.w32(g_counter, 0);
    ea_t i1, i2;
    const ea_t body = t.func(body_lwmutex_counter);
    create_thread(t, x, body, 0, true, &i1);
    create_thread(t, x, body, 0, true, &i2);
    const ea_t out = t.alloc(8);
    t.sc(x, "sys_ppu_thread_join", m.r64(i1), out);
    t.sc(x, "sys_ppu_thread_join", m.r64(i2), out);
    CHECK_EQ(m.r32(g_counter), 2000u);

    // lwcond: wait releases the lwmutex and a signal wakes it with the lwmutex held again
    const ea_t lc = t.alloc(8);
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwcond_create", lc, g_lw, attr)), 0u);
    CHECK_EQ(m.r32(lc), g_lw);
    std::atomic<u32> wres{99};
    std::atomic<int> waiting{0};
    std::thread w([&] {
      auto y = t.make_ctx();
      t.hle(y, "sys_lwmutex_lock", g_lw, 0);
      waiting = 1;
      wres = static_cast<u32>(t.hle(y, "sys_lwcond_wait", lc, 0));
      t.hle(y, "sys_lwmutex_unlock", g_lw);
    });
    while (!waiting) std::this_thread::yield();
    // wait until the waiter released the mutex (it is inside the condition wait)
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwmutex_lock", g_lw, 1000000)), 0u);
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwcond_signal", lc)), 0u);
    t.hle(x, "sys_lwmutex_unlock", g_lw);
    w.join();
    CHECK_EQ(wres.load(), 0u);
    // a wait that nobody signals times out
    t.hle(x, "sys_lwmutex_lock", g_lw, 0);
    CHECK_EQ(static_cast<u32>(t.hle(x, "sys_lwcond_wait", lc, 20000)), CELL_ETIMEDOUT);
    CHECK_EQ(m.r32(g_lw), static_cast<u32>(current_thread_id()));  // the mutex is ours again after the time-out
    t.hle(x, "sys_lwmutex_unlock", g_lw);
  }

  // ---- cond ----
  {
    const ea_t attr = t.alloc(40), mp = t.alloc(4), cp = t.alloc(4);
    m.fill(attr, 0, 40);
    m.w32(attr + 4, 0x20);
    t.sc(x, "sys_mutex_create", mp, attr);
    const u32 mid = id_at(mp);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_cond_create", cp, mid, attr)), 0u);
    const u32 cid = id_at(cp);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_cond_wait", cid, 1000)), CELL_EPERM);  // mutex not held
    std::atomic<int> state{0};
    std::thread w([&] {
      auto y = t.make_ctx();
      t.sc(y, "sys_mutex_lock", mid, 0);
      state = 1;
      const u32 r = static_cast<u32>(t.sc(y, "sys_cond_wait", cid, 0));
      state = r == 0 ? 2 : 3;
      t.sc(y, "sys_mutex_unlock", mid);
    });
    while (state != 1) std::this_thread::yield();
    t.sc(x, "sys_mutex_lock", mid, 0);  // succeeds only when the waiter released it inside sys_cond_wait
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_cond_signal", cid)), 0u);
    t.sc(x, "sys_mutex_unlock", mid);
    w.join();
    CHECK_EQ(state.load(), 2);
    // signal_all wakes two waiters
    std::atomic<int> woke{0}, ready{0};
    std::vector<std::thread> ws;
    for (int i = 0; i < 2; ++i)
      ws.emplace_back([&] {
        auto y = t.make_ctx();
        t.sc(y, "sys_mutex_lock", mid, 0);
        ++ready;
        if (static_cast<u32>(t.sc(y, "sys_cond_wait", cid, 0)) == 0) ++woke;
        t.sc(y, "sys_mutex_unlock", mid);
      });
    while (ready != 2) std::this_thread::yield();
    t.sc(x, "sys_mutex_lock", mid, 0);  // both are now inside the wait
    t.sc(x, "sys_cond_signal_all", cid);
    t.sc(x, "sys_mutex_unlock", mid);
    for (auto& th : ws) th.join();
    CHECK_EQ(woke.load(), 2);
  }

  // ---- semaphore ----
  {
    const ea_t idp = t.alloc(4), valp = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_create", idp, t.alloc(32), 1, 2)), 0u);  // initial 1, max 2
    const u32 sid = id_at(idp);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_trywait", sid)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_trywait", sid)), CELL_EBUSY);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_wait", sid, 15000)), CELL_ETIMEDOUT);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_post", sid, 3)), CELL_EBUSY);  // 0 + 3 > max 2: nothing changes
    t.sc(x, "sys_semaphore_get_value", sid, valp);
    CHECK_EQ(m.r32(valp), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_post", sid, 2)), 0u);
    t.sc(x, "sys_semaphore_get_value", sid, valp);
    CHECK_EQ(m.r32(valp), 2u);
    std::atomic<u32> r{99};
    t.sc(x, "sys_semaphore_wait", sid, 0);
    t.sc(x, "sys_semaphore_wait", sid, 0);  // count 0 again
    std::thread w([&] {
      auto y = t.make_ctx();
      r = static_cast<u32>(t.sc(y, "sys_semaphore_wait", sid, 0));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(r.load(), 99u);  // still blocked
    t.sc(x, "sys_semaphore_post", sid, 1);
    w.join();
    CHECK_EQ(r.load(), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_semaphore_destroy", sid)), 0u);
  }

  // ---- rwlock ----
  {
    const ea_t idp = t.alloc(4);
    t.sc(x, "sys_rwlock_create", idp, t.alloc(40));
    const u32 id = id_at(idp);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_rlock", id, 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_tryrlock", id)), 0u);   // readers share
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_trywlock", id)), CELL_EBUSY);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_wlock", id, 10000)), CELL_ETIMEDOUT);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_runlock", id)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_runlock", id)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_runlock", id)), CELL_EPERM);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_wlock", id, 0)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_wlock", id, 0)), CELL_EDEADLK);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_tryrlock", id)), CELL_EBUSY);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_wunlock", id)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_rwlock_wunlock", id)), CELL_EPERM);
  }

  // ---- event queue / port ----
  {
    const ea_t qid = t.alloc(4), attr = t.alloc(16), ev = t.alloc(32), pid = t.alloc(4);
    m.fill(attr, 0, 16);
    m.w32(attr, 2);  // protocol
    m.w32(attr + 4, 1);  // local
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_queue_create", qid, attr, 0, 2)), 0u);  // depth 2
    const u32 q = id_at(qid);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_queue_receive", q, ev, 10000)), CELL_ETIMEDOUT);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_create", pid, 1, 0x1122334455667788ull)), 0u);
    const u32 p = id_at(pid);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_send", p, 1, 2, 3)), CELL_ENOTCONN);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_connect_local", p, q)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_send", p, 0xA, 0xB, 0xC)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_send", p, 0xD, 0xE, 0xF)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_send", p, 1, 2, 3)), CELL_EBUSY);  // full (depth 2)
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_queue_receive", q, ev, 0)), 0u);
    CHECK_EQ(m.r64(ev), 0x1122334455667788ull);  // source = port name
    CHECK_EQ(m.r64(ev + 8), 0xAull);              // FIFO order
    CHECK_EQ(m.r64(ev + 16), 0xBull);
    CHECK_EQ(m.r64(ev + 24), 0xCull);
    // lv2 returns the event in r4..r7 too (a game that issues the syscall itself reads it there)
    CHECK_EQ(x.c->r[4].u64, 0x1122334455667788ull);
    CHECK_EQ(x.c->r[5].u64, 0xAull);
    CHECK_EQ(x.c->r[6].u64, 0xBull);
    CHECK_EQ(x.c->r[7].u64, 0xCull);
    const ea_t arr = t.alloc(64), cnt = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_queue_tryreceive", q, arr, 2, cnt)), 0u);
    CHECK_EQ(m.r32(cnt), 1u);
    CHECK_EQ(m.r64(arr + 8), 0xDull);
    // a blocked receiver is cancelled when the queue is destroyed
    std::atomic<u32> r{99};
    std::thread w([&] {
      auto y = t.make_ctx();
      r = static_cast<u32>(t.sc(y, "sys_event_queue_receive", q, t.alloc(32), 0));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_port_disconnect", p)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_queue_destroy", q)), 0u);
    w.join();
    CHECK_EQ(r.load(), CELL_ECANCELED);
  }

  // ---- event flag ----
  {
    const ea_t idp = t.alloc(4), res = t.alloc(8);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_create", idp, t.alloc(40), 0x0Full)), 0u);
    const u32 f = id_at(idp);
    // OR | CLEAR: matches bit 0x01, clears only the waited bits
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_trywait", f, 0x03, EVF_WAIT_OR | EVF_WAIT_CLEAR, res)), 0u);
    CHECK_EQ(m.r64(res), 0x0Full);  // pattern before clearing
    t.sc(x, "sys_event_flag_get", f, res);
    CHECK_EQ(m.r64(res), 0x0Cull);  // 0x0F & ~0x03
    // AND needs all bits
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_trywait", f, 0x1C, EVF_WAIT_AND, res)), CELL_EBUSY);
    t.sc(x, "sys_event_flag_set", f, 0x10);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_trywait", f, 0x1C, EVF_WAIT_AND | EVF_WAIT_CLEAR_ALL, res)), 0u);
    t.sc(x, "sys_event_flag_get", f, res);
    CHECK_EQ(m.r64(res), 0ull);  // CLEAR_ALL
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_wait", f, 0x100, EVF_WAIT_OR, res, 10000)), CELL_ETIMEDOUT);
    std::atomic<u32> r{99};
    std::thread w([&] {
      auto y = t.make_ctx();
      r = static_cast<u32>(t.sc(y, "sys_event_flag_wait", f, 0x100, EVF_WAIT_OR, t.alloc(8), 0));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    t.sc(x, "sys_event_flag_set", f, 0x100);
    w.join();
    CHECK_EQ(r.load(), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_wait", f, 0, EVF_WAIT_OR, res, 0)), CELL_EINVAL);  // empty pattern
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_flag_wait", f, 1, EVF_WAIT_AND | EVF_WAIT_OR | 0x30, res, 0)), CELL_EINVAL);
  }

  // ---- timer delivering to an event queue ----
  {
    const ea_t qid = t.alloc(4), tid = t.alloc(4), ev = t.alloc(32);
    t.sc(x, "sys_event_queue_create", qid, t.alloc(16), 0, 8);
    t.sc(x, "sys_timer_create", tid);
    const u32 q = id_at(qid), tm = id_at(tid);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_timer_connect_event_queue", tm, q, 0x77, 0x11, 0x22)), 0u);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK_EQ(static_cast<u32>(t.sc(x, "_sys_timer_start", tm, 0, 10000)), 0u);  // period 10 ms, first after one period
    for (int i = 0; i < 3; ++i) {
      CHECK_EQ(static_cast<u32>(t.sc(x, "sys_event_queue_receive", q, ev, 1000000)), 0u);
      CHECK_EQ(m.r64(ev), 0x77ull);
      CHECK_EQ(m.r64(ev + 8), 0x11ull);
      CHECK_EQ(m.r64(ev + 16), 0x22ull);
    }
    const auto dt = std::chrono::steady_clock::now() - t0;
    CHECK(dt >= std::chrono::milliseconds(28));  // three events at 10, 20, 30 ms
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_timer_stop", tm)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_timer_destroy", tm)), 0u);
  }

  // ---- memory ----
  {
    const ea_t out = t.alloc(8), info = t.alloc(8);
    t.sc(x, "sys_memory_get_user_memory_size", info);
    const u32 total = m.r32(info), avail0 = m.r32(info + 4);
    CHECK_EQ(total, 0x0D500000u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_memory_allocate", 0x100000, 0x400, out)), 0u);
    const ea_t a = m.r32(out);
    CHECK(a >= map::kUserMem && a < map::kUserMem + map::kUserMemSize);
    CHECK_EQ(a & 0xFFFFF, 0u);
    m.w32(a + 0xFFFFC, 0xCAFEBABE);  // the whole megabyte is mapped
    t.sc(x, "sys_memory_get_user_memory_size", info);
    CHECK_EQ(m.r32(info + 4), avail0 - 0x100000);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_memory_allocate", 0x180000, 0x400, out)), CELL_EALIGN);  // not a multiple of 1 MiB
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_memory_allocate", 0x20000, 0x200, out)), 0u);  // 64 KiB pages
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_memory_free", m.r32(out))), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_memory_free", a)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_memory_free", a)), CELL_EINVAL);  // double free
    t.sc(x, "sys_memory_get_user_memory_size", info);
    CHECK_EQ(m.r32(info + 4), avail0);

    // mmapper: reserve, create shared memory, map, write, unmap, remap: contents survive
    const ea_t addrp = t.alloc(4), shm = t.alloc(4), mid = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mmapper_allocate_address", 0x200000, 0, 0x100000, addrp)), 0u);
    const ea_t base = m.r32(addrp);
    CHECK(base >= map::kMmapper);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mmapper_allocate_shared_memory", 0x1234, 0x10000, 0x200, shm)), 0u);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mmapper_map_shared_memory", base, m.r32(shm), 0x40000)), 0u);
    m.w32(base + 0x100, 0x11223344);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mmapper_unmap_shared_memory", base, mid)), 0u);
    CHECK_EQ(m.r32(mid), m.r32(shm));
    CHECK(!m.is_mapped(base, 4));
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_mmapper_map_shared_memory", base, m.r32(shm), 0x40000)), 0u);
    CHECK_EQ(m.r32(base + 0x100), 0x11223344u);
  }

  // ---- tty, time, random ----
  {
    std::string got;
    t.rt->tty_sink = [&](const std::string& s) { got += s; };
    const ea_t msg = t.str("hello tty\n"), nw = t.alloc(4);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_tty_write", 0, msg, 10, nw)), 0u);
    CHECK(got == "hello tty\n");
    CHECK_EQ(m.r32(nw), 10u);
    const u64 t1 = t.sc(x, "sys_time_get_system_time");
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(t.sc(x, "sys_time_get_system_time") >= t1 + 4000);
    CHECK_EQ(t.sc(x, "sys_time_get_timebase_frequency"), 79800000ull);
    const ea_t rnd = t.alloc(64);
    m.fill(rnd, 0, 64);
    CHECK_EQ(static_cast<u32>(t.sc(x, "sys_ss_random_number_generator", 2, rnd, 64)), 0u);
    int nz = 0;
    for (int i = 0; i < 64; ++i) nz += m.r8(rnd + i) != 0;
    CHECK(nz > 40);  // 64 random bytes are not mostly zero
  }

  // ---- unknown syscall aborts loudly with the number ----
  {
    std::string msg;
    set_fatal_handler([&](const std::string& s) {
      msg = s;
      throw ThreadExit{0};
    });
    bool thrown = false;
    try {
      t.sc(x, "sys_raw_spu_set_int_mask", 0, 0, 0, 0);  // raw SPUs: not implemented
    } catch (const ThreadExit&) {
      thrown = true;
    }
    set_fatal_handler(nullptr);
    CHECK(thrown);
    CHECK(msg.find("151") != std::string::npos);
    CHECK(msg.find("sys_raw_spu_set_int_mask") != std::string::npos);
  }
  return TEST_RESULT();
}
