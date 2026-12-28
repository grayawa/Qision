// SPDX-License-Identifier: GPL-3.0-or-later

// Where the head is at this moment, 200 times a second (Pision), a part of xr_host.c: 'IXHN' (kernel/hostlink.h), while
// ikernel asks for it. Apple's own predictor in visionOS runs on the headset's inertial sensor, 800 samples a second.
// Android gives an app none of PICO's, so ikernel makes the samples from these poses (kernel/vision_motion.h).
//
// A thread of its own: the frames' thread waits for the display, and 90 poses a second are too few. It reads the
// runtime and changes nothing. All it knows of the host is below, handed over under a lock; xr_record.h says when.
//
// It includes nothing of the host's, for it is no unit of its own: xr_host.c's state is above it.

enum { kMotionMagic = 0x4e485849 /* 'IXHN' */, kMotionBeat = 5000000 /* ns */ };

struct MotionSample {
  uint32_t magic, flags;
  uint64_t time_ns;
  uint32_t room;
  IdtrPose head;
  float velocity[3], angular_velocity[3];
};
_Static_assert(sizeof(struct MotionSample) == 72, "'IXHN'");

static struct {
  pthread_mutex_t lock;
  // The room: LOCAL in it, and its number as the record has it. That number holds from one time to another. In
  // between, LOCAL has jumped, nobody knows how far, and visionOS has not heard of it yet.
  struct Xroom room;
  uint32_t number;
  XrTime from, until;  // until 0: for good
  bool shows;          // visionOS draws for the head
  pthread_t thread;
  bool runs;
  atomic_bool stop;
  struct MotionSample sample;  // what Java reads, in place
  uint64_t taken, refused;
  int64_t since_ns;
} motion_ = {.lock = PTHREAD_MUTEX_INITIALIZER};

static void motion_begin(uint32_t number) {
  pthread_mutex_lock(&motion_.lock);
  xroom_init(&motion_.room);
  motion_.number = number;
  motion_.from = motion_.until = 0;
  motion_.shows = false;
  pthread_mutex_unlock(&motion_.lock);
}

// LOCAL jumps, to a pose in the one before.
static void motion_recentred(XrTime at, XroomPose in_previous) {
  pthread_mutex_lock(&motion_.lock);
  xroom_jumps(&motion_.room, at, in_previous);
  pthread_mutex_unlock(&motion_.lock);
}

// LOCAL jumps, nobody knows how far.
static void motion_jumps(XrTime at) {
  pthread_mutex_lock(&motion_.lock);
  if (!motion_.until || at < motion_.until) motion_.until = at;
  pthread_mutex_unlock(&motion_.lock);
}

// visionOS has the room after the jump at that time, under this number.
static void motion_goes_on(uint32_t number, XrTime jumped) {
  pthread_mutex_lock(&motion_.lock);
  motion_.number = number;
  motion_.from = jumped;
  if (motion_.until <= jumped) motion_.until = 0;  // not where the next one is announced already
  pthread_mutex_unlock(&motion_.lock);
}

// Once a frame. False too when no frames come any more.
static void motion_shows(bool shows) {
  pthread_mutex_lock(&motion_.lock);
  motion_.shows = shows;
  pthread_mutex_unlock(&motion_.lock);
}

// LOCAL in the room at a time that is now, or false: visionOS must not hear of the head.
static bool motion_room(XrTime now, XroomPose* local, uint32_t* number) {
  pthread_mutex_lock(&motion_.lock);
  xroom_passed(&motion_.room, now);
  *local = xroom_local(&motion_.room, now);
  *number = motion_.number;
  const bool known = motion_.shows && now >= motion_.from && (!motion_.until || now < motion_.until);
  pthread_mutex_unlock(&motion_.lock);
  return known;
}

// One sample, if there is one to be had. True: in motion_.sample.
static bool motion_look(void) {
  struct MotionSample* m = &motion_.sample;
  memset(m, 0, sizeof *m);
  if (!(atomic_load(&g.tracking_wanted) & kIdtrNow) || !g.from_timespec) return false;
  struct timespec ts;
  XrTime now;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  XroomPose local;
  if (g.from_timespec(g.instance, &ts, &now) != XR_SUCCESS || !motion_room(now, &local, &m->room)) return false;
  XrSpaceVelocity v = {XR_TYPE_SPACE_VELOCITY};
  XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
  loc.next = &v;
  if (XR_FAILED(xrLocateSpace(g.view, g.local, now, &loc))) return false;
  m->flags = record_pose(local, loc.locationFlags, &loc.pose, &m->head);
  if (!m->flags) return false;
  if (record_vector(local, v.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT, v.linearVelocity, m->velocity))
    m->flags |= kIdtrVelocityValid;
  if (record_vector(local, v.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT, v.angularVelocity, m->angular_velocity))
    m->flags |= kIdtrAngularVelocityValid;
  m->magic = kMotionMagic;
  m->time_ns = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
  return true;
}

static void motion_report(int64_t now) {
  if (now - motion_.since_ns < 5000000000LL) return;
  if (motion_.since_ns && motion_.taken + motion_.refused)
    LOGI("the head now, for visionOS's predictor: %.1f a second, %llu not taken", motion_.taken * 1e9 / (now - motion_.since_ns),
         (unsigned long long)motion_.refused);
  motion_.taken = motion_.refused = 0;
  motion_.since_ns = now;
}

static void* motion_main(void* arg) {
  (void)arg;
  JNIEnv* env = NULL;
  if ((*g.vm)->AttachCurrentThread(g.vm, &env, NULL) != JNI_OK) return NULL;
  pthread_setname_np(pthread_self(), "pision-motion");
  jobject buffer = (*env)->NewDirectByteBuffer(env, &motion_.sample, sizeof motion_.sample);
  int64_t next = mono_ns();
  while (buffer && !atomic_load(&motion_.stop)) {
    if (motion_look()) call_java_tracking(env, buffer, false) ? ++motion_.taken : ++motion_.refused;
    const int64_t now = mono_ns();
    motion_report(now);
    // Nobody asks: look again in a while. Late: go on from now, without a bunch.
    next = atomic_load(&g.tracking_wanted) & kIdtrNow ? (next + kMotionBeat > now ? next + kMotionBeat : now + kMotionBeat)
                                                      : now + 50000000;
    const int64_t left = next - mono_ns();
    if (left > 0) usleep((useconds_t)(left / 1000));
  }
  memset(&motion_.sample, 0, sizeof motion_.sample);
  (*g.vm)->DetachCurrentThread(g.vm);
  return NULL;
}

// With the session's spaces: after they are made, and before they go.
static void motion_start(void) {
#ifndef XR_NO_MOTION_THREAD  // a computer's test has one clock, and looks by itself
  if (motion_.runs || !atomic_load(&g.tracking_offered) || !g.from_timespec) return;
  atomic_store(&motion_.stop, false);
  motion_.runs = !pthread_create(&motion_.thread, NULL, motion_main, NULL);
  if (!motion_.runs) LOGW("no thread for the head's motion");
#else
  (void)motion_main;
#endif
}
static void motion_stop(void) {
  if (!motion_.runs) return;
  atomic_store(&motion_.stop, true);
  pthread_join(motion_.thread, NULL);
  motion_.runs = false;
}
