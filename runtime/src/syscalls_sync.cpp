// lv2 syscalls: mutex, cond, semaphore, rwlock, event queue / port / flag, timer.
#include "internal.hpp"

namespace ps3rt {
namespace {

Kernel& K() { return Runtime::get().kernel; }
u64 self() { return current_thread_id(); }
inline u64 SR(s32 c) { return static_cast<u64>(static_cast<s64>(c)); }

// ---- mutex ----

u64 sys_mutex_create(Args& a) {
  // (u32* id, attr*) attr: +4 recursive (0x10 recursive, 0x20 not)
  if (!a.mem.is_mapped(a.ptr(0), 4) || !a.mem.is_mapped(a.ptr(1), 40)) return R(CELL_EFAULT);
  const u32 rec = a.mem.r32(a.ptr(1) + 4);
  if (rec != 0x10 && rec != 0x20) return R(CELL_EINVAL);
  a.mem.w32(a.ptr(0), K().mutexes.add(std::make_shared<KMutex>(rec == 0x10)));
  return R(CELL_OK);
}
u64 sys_mutex_destroy(Args& a) {
  auto m = K().mutexes.get(a.u32_(0));
  if (!m) return R(CELL_ESRCH);
  if (m->busy()) return R(CELL_EBUSY);
  K().mutexes.remove(a.u32_(0));
  m->kill();
  return R(CELL_OK);
}
u64 sys_mutex_lock(Args& a) {
  auto m = K().mutexes.get(a.u32_(0));
  return m ? SR(m->lock(self(), a.u64_(1))) : R(CELL_ESRCH);
}
u64 sys_mutex_trylock(Args& a) {
  auto m = K().mutexes.get(a.u32_(0));
  return m ? SR(m->trylock(self())) : R(CELL_ESRCH);
}
u64 sys_mutex_unlock(Args& a) {
  auto m = K().mutexes.get(a.u32_(0));
  return m ? SR(m->unlock(self())) : R(CELL_ESRCH);
}

// ---- cond ----

u64 sys_cond_create(Args& a) {
  // (u32* id, mutex_id, attr*)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  auto m = K().mutexes.get(a.u32_(1));
  if (!m) return R(CELL_ESRCH);
  a.mem.w32(a.ptr(0), K().conds.add(std::make_shared<KCond>(m)));
  return R(CELL_OK);
}
u64 sys_cond_destroy(Args& a) {
  auto c = K().conds.get(a.u32_(0));
  if (!c) return R(CELL_ESRCH);
  if (c->busy()) return R(CELL_EBUSY);
  K().conds.remove(a.u32_(0));
  c->kill();
  return R(CELL_OK);
}
u64 sys_cond_wait(Args& a) {
  auto c = K().conds.get(a.u32_(0));
  return c ? SR(c->wait(self(), a.u64_(1))) : R(CELL_ESRCH);
}
u64 sys_cond_signal(Args& a) {
  auto c = K().conds.get(a.u32_(0));
  return c ? SR(c->signal()) : R(CELL_ESRCH);
}
u64 sys_cond_signal_all(Args& a) {
  auto c = K().conds.get(a.u32_(0));
  return c ? SR(c->signal_all()) : R(CELL_ESRCH);
}
u64 sys_cond_signal_to(Args& a) {
  auto c = K().conds.get(a.u32_(0));
  return c ? SR(c->signal_to(a.u32_(1))) : R(CELL_ESRCH);
}

// ---- semaphore ----

u64 sys_semaphore_create(Args& a) {
  // (u32* id, attr*, s32 initial, s32 max)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  const s32 init = a.s32_(2), max = a.s32_(3);
  if (max <= 0 || init < 0 || init > max) return R(CELL_EINVAL);
  a.mem.w32(a.ptr(0), K().semaphores.add(std::make_shared<KSemaphore>(init, max)));
  return R(CELL_OK);
}
u64 sys_semaphore_destroy(Args& a) {
  auto s = K().semaphores.get(a.u32_(0));
  if (!s) return R(CELL_ESRCH);
  if (s->busy()) return R(CELL_EBUSY);
  K().semaphores.remove(a.u32_(0));
  s->kill();
  return R(CELL_OK);
}
u64 sys_semaphore_wait(Args& a) {
  auto s = K().semaphores.get(a.u32_(0));
  return s ? SR(s->wait(a.u64_(1))) : R(CELL_ESRCH);
}
u64 sys_semaphore_trywait(Args& a) {
  auto s = K().semaphores.get(a.u32_(0));
  return s ? SR(s->trywait()) : R(CELL_ESRCH);
}
u64 sys_semaphore_post(Args& a) {
  auto s = K().semaphores.get(a.u32_(0));
  return s ? SR(s->post(a.s32_(1))) : R(CELL_ESRCH);
}
u64 sys_semaphore_get_value(Args& a) {
  auto s = K().semaphores.get(a.u32_(0));
  if (!s) return R(CELL_ESRCH);
  if (!a.mem.is_mapped(a.ptr(1), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(1), static_cast<u32>(s->value()));
  return R(CELL_OK);
}

// ---- rwlock ----

u64 sys_rwlock_create(Args& a) {
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(0), K().rwlocks.add(std::make_shared<KRwLock>()));
  return R(CELL_OK);
}
u64 sys_rwlock_destroy(Args& a) {
  auto l = K().rwlocks.get(a.u32_(0));
  if (!l) return R(CELL_ESRCH);
  if (l->busy()) return R(CELL_EBUSY);
  K().rwlocks.remove(a.u32_(0));
  l->kill();
  return R(CELL_OK);
}
u64 sys_rwlock_rlock(Args& a) { auto l = K().rwlocks.get(a.u32_(0)); return l ? SR(l->rlock(a.u64_(1))) : R(CELL_ESRCH); }
u64 sys_rwlock_tryrlock(Args& a) { auto l = K().rwlocks.get(a.u32_(0)); return l ? SR(l->tryrlock()) : R(CELL_ESRCH); }
u64 sys_rwlock_runlock(Args& a) { auto l = K().rwlocks.get(a.u32_(0)); return l ? SR(l->runlock()) : R(CELL_ESRCH); }
u64 sys_rwlock_wlock(Args& a) { auto l = K().rwlocks.get(a.u32_(0)); return l ? SR(l->wlock(self(), a.u64_(1))) : R(CELL_ESRCH); }
u64 sys_rwlock_trywlock(Args& a) { auto l = K().rwlocks.get(a.u32_(0)); return l ? SR(l->trywlock(self())) : R(CELL_ESRCH); }
u64 sys_rwlock_wunlock(Args& a) { auto l = K().rwlocks.get(a.u32_(0)); return l ? SR(l->wunlock(self())) : R(CELL_ESRCH); }

// ---- event queue / port ----

u64 sys_event_queue_create(Args& a) {
  // (u32* id, attr*, u64 key, s32 size)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  const s32 size = a.s32_(3);
  if (size <= 0 || size > 127) return R(CELL_EINVAL);
  const u32 id = K().queues.add(std::make_shared<KEventQueue>(static_cast<u32>(size)));
  if (a.u64_(2)) K().register_queue_key(a.u64_(2), id);
  a.mem.w32(a.ptr(0), id);
  return R(CELL_OK);
}
u64 sys_event_queue_destroy(Args& a) {
  auto q = K().queues.remove(a.u32_(0));
  if (!q) return R(CELL_ESRCH);
  K().unregister_queue(a.u32_(0));
  q->kill();
  return R(CELL_OK);
}
void put_event(Memory& m, ea_t p, const KEvent& e) {
  m.w64(p, e.source);
  m.w64(p + 8, e.data1);
  m.w64(p + 16, e.data2);
  m.w64(p + 24, e.data3);
}
u64 sys_event_queue_receive(Args& a) {
  // (id, sys_event_t* event, timeout)
  auto q = K().queues.get(a.u32_(0));
  if (!q) return R(CELL_ESRCH);
  if (!a.mem.is_mapped(a.ptr(1), 32)) return R(CELL_EFAULT);
  KEvent e;
  const s32 r = q->receive(e, a.u64_(2));
  if (r == 0) {
    put_event(a.mem, a.ptr(1), e);
    // lv2 also returns the event in r4..r7: the libsysmodule wrapper stores them into *event, and a game that issues the syscall itself
    // (Tales of Xillia's audio thread) reads the payload there
    a.ctx.r[4].u64 = e.source;
    a.ctx.r[5].u64 = e.data1;
    a.ctx.r[6].u64 = e.data2;
    a.ctx.r[7].u64 = e.data3;
  }
  return SR(r);
}
u64 sys_event_queue_tryreceive(Args& a) {
  // (id, sys_event_t* events, max, u32* count)
  auto q = K().queues.get(a.u32_(0));
  if (!q) return R(CELL_ESRCH);
  const u32 max = a.u32_(2);
  if (!a.mem.is_mapped(a.ptr(3), 4) || !a.mem.is_mapped(a.ptr(1), static_cast<u64>(max) * 32)) return R(CELL_EFAULT);
  const auto ev = q->try_receive(max);
  for (size_t i = 0; i < ev.size(); ++i) put_event(a.mem, a.ptr(1) + static_cast<u32>(i) * 32, ev[i]);
  a.mem.w32(a.ptr(3), static_cast<u32>(ev.size()));
  return R(CELL_OK);
}
u64 sys_event_queue_drain(Args& a) {
  auto q = K().queues.get(a.u32_(0));
  if (!q) return R(CELL_ESRCH);
  q->drain();
  return R(CELL_OK);
}
u64 sys_event_port_create(Args& a) {
  // (u32* id, port_type, u64 name)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  auto p = std::make_shared<KEventPort>();
  p->name = a.u64_(2);
  const u32 id = K().ports.add(p);
  p->id = id;
  a.mem.w32(a.ptr(0), id);
  return R(CELL_OK);
}
u64 sys_event_port_destroy(Args& a) {
  auto p = K().ports.get(a.u32_(0));
  if (!p) return R(CELL_ESRCH);
  if (p->queue_id) return R(CELL_EISCONN);
  K().ports.remove(a.u32_(0));
  return R(CELL_OK);
}
u64 sys_event_port_connect_local(Args& a) {
  auto p = K().ports.get(a.u32_(0));
  if (!p) return R(CELL_ESRCH);
  if (!K().queues.get(a.u32_(1))) return R(CELL_ESRCH);
  if (p->queue_id) return R(CELL_EISCONN);
  p->queue_id = a.u32_(1);
  return R(CELL_OK);
}
u64 sys_event_port_disconnect(Args& a) {
  auto p = K().ports.get(a.u32_(0));
  if (!p) return R(CELL_ESRCH);
  if (!p->queue_id) return R(CELL_ENOTCONN);
  p->queue_id = 0;
  return R(CELL_OK);
}
u64 sys_event_port_send(Args& a) {
  auto p = K().ports.get(a.u32_(0));
  if (!p) return R(CELL_ESRCH);
  if (!p->queue_id) return R(CELL_ENOTCONN);
  auto q = K().queues.get(p->queue_id);
  if (!q) return R(CELL_ENOTCONN);
  KEvent e;
  e.source = p->name ? p->name : (static_cast<u64>(1) << 32) | p->id;
  e.data1 = a.u64_(1);
  e.data2 = a.u64_(2);
  e.data3 = a.u64_(3);
  return SR(q->send(e));
}

// ---- event flag ----

u64 sys_event_flag_create(Args& a) {
  // (u32* id, attr*, u64 init)
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(0), K().flags.add(std::make_shared<KEventFlag>(a.u64_(2))));
  return R(CELL_OK);
}
u64 sys_event_flag_destroy(Args& a) {
  auto f = K().flags.get(a.u32_(0));
  if (!f) return R(CELL_ESRCH);
  if (f->busy()) return R(CELL_EBUSY);
  K().flags.remove(a.u32_(0));
  f->kill();
  return R(CELL_OK);
}
bool valid_mode(u32 m) {
  const u32 w = m & 0x3, c = m & 0x30;
  return (w == EVF_WAIT_AND || w == EVF_WAIT_OR) && c != 0x30;
}
u64 sys_event_flag_wait(Args& a) {
  // (id, u64 pattern, u32 mode, u64* result, u64 timeout)
  auto f = K().flags.get(a.u32_(0));
  if (!f) return R(CELL_ESRCH);
  if (!valid_mode(a.u32_(2)) || a.u64_(1) == 0) return R(CELL_EINVAL);
  u64 res = 0;
  const s32 r = f->wait(a.u64_(1), a.u32_(2), &res, a.u64_(4));
  if (a.ptr(3) && a.mem.is_mapped(a.ptr(3), 8)) a.mem.w64(a.ptr(3), res);
  return SR(r);
}
u64 sys_event_flag_trywait(Args& a) {
  auto f = K().flags.get(a.u32_(0));
  if (!f) return R(CELL_ESRCH);
  if (!valid_mode(a.u32_(2)) || a.u64_(1) == 0) return R(CELL_EINVAL);
  u64 res = 0;
  const s32 r = f->trywait(a.u64_(1), a.u32_(2), &res);
  if (a.ptr(3) && a.mem.is_mapped(a.ptr(3), 8)) a.mem.w64(a.ptr(3), res);
  return SR(r);
}
u64 sys_event_flag_set(Args& a) { auto f = K().flags.get(a.u32_(0)); return f ? SR(f->set(a.u64_(1))) : R(CELL_ESRCH); }
u64 sys_event_flag_clear(Args& a) { auto f = K().flags.get(a.u32_(0)); return f ? SR(f->clear(a.u64_(1))) : R(CELL_ESRCH); }
u64 sys_event_flag_get(Args& a) {
  auto f = K().flags.get(a.u32_(0));
  if (!f) return R(CELL_ESRCH);
  if (!a.mem.is_mapped(a.ptr(1), 8)) return R(CELL_EFAULT);
  a.mem.w64(a.ptr(1), f->get());
  return R(CELL_OK);
}
u64 sys_event_flag_cancel(Args& a) {
  auto f = K().flags.get(a.u32_(0));
  if (!f) return R(CELL_ESRCH);
  const u32 n = f->cancel(0);
  if (a.ptr(1) && a.mem.is_mapped(a.ptr(1), 4)) a.mem.w32(a.ptr(1), n);
  return R(CELL_OK);
}

// ---- timer ----

u64 sys_timer_create(Args& a) {
  if (!a.mem.is_mapped(a.ptr(0), 4)) return R(CELL_EFAULT);
  a.mem.w32(a.ptr(0), K().timers.add(std::make_shared<KTimer>()));
  return R(CELL_OK);
}
u64 sys_timer_destroy(Args& a) {
  auto t = K().timers.get(a.u32_(0));
  if (!t) return R(CELL_ESRCH);
  if (t->running()) return R(CELL_EBUSY);
  K().timers.remove(a.u32_(0));
  return R(CELL_OK);
}
u64 sys_timer_connect_event_queue(Args& a) {
  // (timer, queue, u64 name, u64 data1, u64 data2)
  auto t = K().timers.get(a.u32_(0));
  auto q = K().queues.get(a.u32_(1));
  if (!t || !q) return R(CELL_ESRCH);
  if (t->queue) return R(CELL_EISCONN);
  t->queue = q;
  t->source = a.u64_(2);
  t->data1 = a.u64_(3);
  t->data2 = a.u64_(4);
  return R(CELL_OK);
}
u64 sys_timer_disconnect_event_queue(Args& a) {
  auto t = K().timers.get(a.u32_(0));
  if (!t) return R(CELL_ESRCH);
  if (!t->queue) return R(CELL_ENOTCONN);
  if (t->running()) return R(CELL_EISCONN);
  t->queue.reset();
  return R(CELL_OK);
}
u64 _sys_timer_start(Args& a) {
  // (timer, s64 base_time, s64 period): base_time 0 = start now (first expiry after one period)
  auto t = K().timers.get(a.u32_(0));
  if (!t) return R(CELL_ESRCH);
  if (!t->queue) return R(CELL_ENOTCONN);
  const u64 base_time = a.u64_(1), period = a.u64_(2);
  if (base_time == 0 && period == 0) return R(CELL_EINVAL);
  const u64 first = base_time ? base_time : system_time_us() + period;
  return SR(t->start(t->queue, t->source, t->data1, t->data2, first, period));
}
u64 sys_timer_stop(Args& a) {
  auto t = K().timers.get(a.u32_(0));
  if (!t) return R(CELL_ESRCH);
  t->stop();
  return R(CELL_OK);
}

}  // namespace

void register_syscalls_sync(Runtime&) {
  SYSCALL(sys_mutex_create); SYSCALL(sys_mutex_destroy); SYSCALL(sys_mutex_lock); SYSCALL(sys_mutex_trylock); SYSCALL(sys_mutex_unlock);
  SYSCALL(sys_cond_create); SYSCALL(sys_cond_destroy); SYSCALL(sys_cond_wait); SYSCALL(sys_cond_signal); SYSCALL(sys_cond_signal_all);
  SYSCALL(sys_cond_signal_to);
  SYSCALL(sys_semaphore_create); SYSCALL(sys_semaphore_destroy); SYSCALL(sys_semaphore_wait); SYSCALL(sys_semaphore_trywait);
  SYSCALL(sys_semaphore_post); SYSCALL(sys_semaphore_get_value);
  SYSCALL(sys_rwlock_create); SYSCALL(sys_rwlock_destroy); SYSCALL(sys_rwlock_rlock); SYSCALL(sys_rwlock_tryrlock);
  SYSCALL(sys_rwlock_runlock); SYSCALL(sys_rwlock_wlock); SYSCALL(sys_rwlock_trywlock); SYSCALL(sys_rwlock_wunlock);
  SYSCALL(sys_event_queue_create); SYSCALL(sys_event_queue_destroy); SYSCALL(sys_event_queue_receive);
  SYSCALL(sys_event_queue_tryreceive); SYSCALL(sys_event_queue_drain);
  SYSCALL(sys_event_port_create); SYSCALL(sys_event_port_destroy); SYSCALL(sys_event_port_connect_local);
  SYSCALL(sys_event_port_disconnect); SYSCALL(sys_event_port_send);
  SYSCALL(sys_event_flag_create); SYSCALL(sys_event_flag_destroy); SYSCALL(sys_event_flag_wait); SYSCALL(sys_event_flag_trywait);
  SYSCALL(sys_event_flag_set); SYSCALL(sys_event_flag_clear); SYSCALL(sys_event_flag_get); SYSCALL(sys_event_flag_cancel);
  SYSCALL(sys_timer_create); SYSCALL(sys_timer_destroy); SYSCALL(sys_timer_connect_event_queue);
  SYSCALL(sys_timer_disconnect_event_queue); SYSCALL(_sys_timer_start); SYSCALL(sys_timer_stop);
}

}  // namespace ps3rt
