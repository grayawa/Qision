// SPDX-License-Identifier: GPL-3.0-or-later

// PICO's tracking for visionOS's arkitd (Pision), a part of xr_host.c: in the full VR mode one record a frame
// (kernel/vision_tracking_layout.h) with the head, and both hands and the gaze only while ikernel asks for
// them ('IXTW', kernel/hostlink.h).
//
// It goes beside the head's pose and the natural input ('IXHP', 'IXNI'), which know nothing of it: hands and
// gaze are read once more for it, for they go out as the runtime has them, with no filter and no reach.
// Every pose is in the axes of the host's room (xr_room.h), as those two have them. No value of a hand or of
// the gaze is ever logged: only how many records went, and how many had what.
//
// It includes nothing of the host's, for it is no unit of its own: xr_host.c's state is above it.
#include "../../../kernel/vision_tracking_layout.h"

static struct {
  IdtrRecord record;  // what Java reads, in place
  jobject buffer;     // and as a buffer of its own
  uint32_t number;
  uint32_t room;      // goes on from session to session
  bool sends;         // ikernel has records of ours, and no last one
  bool jumps;         // LOCAL jumps then, nobody knows how far
  XrTime jumps_at;
  bool worn_known, worn;
  struct {
    bool found, pinching, cut;
    uint32_t times_found, pinches;
  } hand[kHands];
  int64_t since_ns;
  uint64_t taken, refused, with_hand[kHands], with_gaze, old_gaze, untold_gaze, with_state[4];
} record_;

_Static_assert(kIdtrOrientationValid == XR_SPACE_LOCATION_ORIENTATION_VALID_BIT &&
               kIdtrPositionValid == XR_SPACE_LOCATION_POSITION_VALID_BIT &&
               kIdtrOrientationTracked == XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT &&
               kIdtrPositionTracked == XR_SPACE_LOCATION_POSITION_TRACKED_BIT, "OpenXR's own flags");
_Static_assert(kIdtrJoints == XR_HAND_JOINT_COUNT_EXT, "OpenXR's joints");

// The head between the frames (xr_motion.h) has the same room under the same number.
static void motion_begin(uint32_t number);
static void motion_jumps(XrTime at);
static void motion_goes_on(uint32_t number, XrTime jumped);
static void motion_shows(bool shows);

static void record_begin(void) {
  const uint32_t number = record_.number, room = record_.room;
  const jobject buffer = record_.buffer;
  memset(&record_, 0, sizeof record_);
  record_.number = number, record_.room = room + 1, record_.buffer = buffer;
  motion_begin(record_.room);
}

// LOCAL jumps, and the runtime does not say how far (full_recentre).
static void record_jumps(XrTime at) {
  record_.jumps = true;
  record_.jumps_at = at;
  motion_jumps(at);
}

static void record_worn(bool worn) {
  record_.worn_known = true;
  record_.worn = worn;
}

static bool finite3(XrVector3f v) { return isfinite(v.x) && isfinite(v.y) && isfinite(v.z); }

// A pose the runtime gave, into the room's axes. What is not known is zero. Returns its flags.
static uint32_t record_pose(XroomPose local, XrSpaceLocationFlags known, const XrPosef* p, IdtrPose* out) {
  uint32_t flags = known & 15;
  const XrQuaternionf q = p->orientation;
  const float square = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  if (!(square > 0.5f && square < 2)) flags &= ~(kIdtrOrientationValid | kIdtrOrientationTracked);
  if (!finite3(p->position)) flags &= ~(kIdtrPositionValid | kIdtrPositionTracked);
  memset(out, 0, sizeof *out);
  if (flags & kIdtrPositionValid) {
    const XrayV3 at = xroom_point(local, xv(p->position));
    out->position[0] = at.x, out->position[1] = at.y, out->position[2] = at.z;
  }
  if (flags & kIdtrOrientationValid) {
    const XrayQuat turn = xroom_unit(xroom_times(local.turn, xroom_unit(xq(q))));
    out->orientation[0] = turn.x, out->orientation[1] = turn.y, out->orientation[2] = turn.z, out->orientation[3] = turn.w;
  }
  return flags;
}

static bool record_vector(XroomPose local, bool known, XrVector3f v, float out[3]) {
  if (!known || !finite3(v)) return false;
  const XrayV3 r = xray_rotate(local.turn, xv(v));
  out[0] = r.x, out[1] = r.y, out[2] = r.z;
  return true;
}

static void record_head(IdtrRecord* r, XroomPose local, XrTime time) {
  XrSpaceVelocity v = {XR_TYPE_SPACE_VELOCITY};
  XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
  loc.next = &v;
  if (XR_FAILED(xrLocateSpace(g.view, g.local, time, &loc))) return;
  r->head_flags = record_pose(local, loc.locationFlags, &loc.pose, &r->head);
  if (!r->head_flags) return;
  if (record_vector(local, v.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT, v.linearVelocity, r->velocity))
    r->head_flags |= kIdtrVelocityValid;
  if (record_vector(local, v.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT, v.angularVelocity, r->angular_velocity))
    r->head_flags |= kIdtrAngularVelocityValid;
}

// Normal: seen in all six degrees. Limited: guessed, or only which way it looks. Lost: not even that.
static uint32_t record_state(uint32_t head) {
  const uint32_t both = kIdtrOrientationValid | kIdtrPositionValid, seen = kIdtrOrientationTracked | kIdtrPositionTracked;
  if (!(head & kIdtrOrientationValid)) return kIdtrStateLost;
  return (head & (both | seen)) == (both | seen) ? kIdtrStateNormal : kIdtrStateLimited;
}

// The wrist as the runtime has it for a moment, or false.
static bool record_wrist(int h, XrTime time, XrPosef* out) {
  XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT] = {0};
  XrHandJointLocationsEXT locations = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
  locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
  locations.jointLocations = joints;
  XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
  li.baseSpace = g.local;
  li.time = time;
  if (XR_FAILED(g.locate_joints(g.trackers[h], &li, &locations)) || !locations.isActive) return false;
  const XrSpaceLocationFlags both = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  *out = joints[XR_HAND_JOINT_WRIST_EXT].pose;
  return (joints[XR_HAND_JOINT_WRIST_EXT].locationFlags & both) == both && finite3(out->position);
}

// From one pose of the wrist to a later one: metres and radians a second, in LOCAL's axes. False for a jump, which is
// the room's or the tracker's and no hand's.
static bool record_way(const XrPosef* a, const XrPosef* b, float seconds, XrayV3* moves, XrayV3* turns) {
  *moves = xray_scale(xray_sub(xv(b->position), xv(a->position)), 1 / seconds);
  XrayQuat q = xroom_times(xroom_unit(xq(b->orientation)), xray_conj(xroom_unit(xq(a->orientation))));
  if (q.w < 0) q = (XrayQuat){-q.x, -q.y, -q.z, -q.w};
  const XrayV3 axis = xray_v3(q.x, q.y, q.z);
  const float sine = xray_length(axis);
  *turns = xray_scale(axis, (sine > 1e-6f ? 2 * atan2f(sine, q.w) / sine : 2) / seconds);
  return xray_length(*moves) < 10 && xray_length(*turns) < 50;  // NaN is not
}

// PICO's runtime gives poses and no velocities. It answers for the moment asked for, along a straight line and only
// for some 44 ms of time, and holds the hand still before and after (docs/vision/tracking.md). So the wrist is
// asked for once before the moment and once after it, and the faster way of the two is the one that was not held. All
// three answers come from the same sample: a new one does not look like a movement.
#define RECORD_BESIDE 20000000  // ns
static void record_velocity(IdtrHand* out, int h, XroomPose local, XrTime time, const XrPosef* at) {
  const uint32_t both = kIdtrWristVelocity | kIdtrWristAngularVelocity;
  XrPosef before, after;
  XrayV3 moves[2], turns[2];
  if ((out->flags & both) == both || !record_wrist(h, time - RECORD_BESIDE, &before) ||
      !record_wrist(h, time + RECORD_BESIDE, &after) || !record_way(&before, at, RECORD_BESIDE / 1e9f, &moves[0], &turns[0]) ||
      !record_way(at, &after, RECORD_BESIDE / 1e9f, &moves[1], &turns[1]))
    return;
  const XrayV3 m = moves[xray_length(moves[1]) > xray_length(moves[0])], t = turns[xray_length(turns[1]) > xray_length(turns[0])];
  if (!(out->flags & kIdtrWristVelocity) && record_vector(local, true, (XrVector3f){m.x, m.y, m.z}, out->velocity))
    out->flags |= kIdtrWristVelocity;
  if (!(out->flags & kIdtrWristAngularVelocity) &&
      record_vector(local, true, (XrVector3f){t.x, t.y, t.z}, out->angular_velocity))
    out->flags |= kIdtrWristAngularVelocity;
}

static void record_joints(IdtrHand* out, int h, XroomPose local, XrTime time) {
  if (!g.trackers[h]) return;
  XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT] = {0};
  XrHandJointVelocityEXT moves[XR_HAND_JOINT_COUNT_EXT] = {0};
  XrHandJointVelocitiesEXT velocities = {XR_TYPE_HAND_JOINT_VELOCITIES_EXT};
  velocities.jointCount = XR_HAND_JOINT_COUNT_EXT;
  velocities.jointVelocities = moves;
  XrHandJointLocationsEXT locations = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
  locations.next = &velocities;
  locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
  locations.jointLocations = joints;
  XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
  li.baseSpace = g.local;
  li.time = time;
  if (XR_FAILED(g.locate_joints(g.trackers[h], &li, &locations)) || !locations.isActive) return;
  uint32_t any = 0;
  for (int j = 0; j < kIdtrJoints; ++j) {
    IdtrJoint* to = &out->joints[j];
    any |= to->flags = record_pose(local, joints[j].locationFlags, &joints[j].pose, &to->pose);
    if (to->flags && isfinite(joints[j].radius) && joints[j].radius > 0) to->radius = joints[j].radius;
  }
  if (!(any & kIdtrPositionValid)) return;
  out->flags |= kIdtrHandTracked;
  const XrHandJointVelocityEXT* wrist = &moves[XR_HAND_JOINT_WRIST_EXT];
  if (record_vector(local, wrist->velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT, wrist->linearVelocity, out->velocity))
    out->flags |= kIdtrWristVelocity;
  if (record_vector(local, wrist->velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT, wrist->angularVelocity,
                    out->angular_velocity))
    out->flags |= kIdtrWristAngularVelocity;
  const XrHandJointLocationEXT* at = &joints[XR_HAND_JOINT_WRIST_EXT];
  if ((at->locationFlags & 3) == 3 && finite3(at->pose.position)) record_velocity(out, h, local, time, &at->pose);
}

// The runtime's own pinch strength, where the hand's profile has it.
static void record_strength(IdtrHand* out, int h) {
  if (!g.hand_profile[h] || !g.focused) return;
  XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
  gi.action = g.select;
  gi.subactionPath = g.hands[h];
  XrActionStateFloat st = {XR_TYPE_ACTION_STATE_FLOAT};
  if (xrGetActionStateFloat(g.session, &gi, &st) != XR_SUCCESS || !st.isActive || !isfinite(st.currentState)) return;
  out->strength = fminf(fmaxf(st.currentState, 0), 1);
  out->flags |= kIdtrStrengthKnown;
}

// The pinch is the one visionOS hears of in the same frame ('IXNI'), so that the two never disagree: not
// one that is the host's own buttons', nor a controller's trigger. Cut off: it ended, and the fingers did not
// open, or are not seen.
static void record_hand(IdtrHand* out, int h, XroomPose local, XrTime time, bool asked) {
  if (asked) {
    record_joints(out, h, local, time);
    record_strength(out, h);
  }
  const bool found = out->flags & kIdtrHandTracked;
  const bool pinching = asked && g.input.pinching[h] && g.full.wand < 0;
  if (found && !record_.hand[h].found) ++record_.hand[h].times_found;
  if (pinching && !record_.hand[h].pinching) {
    ++record_.hand[h].pinches;
    record_.hand[h].cut = false;
  } else if (!pinching && record_.hand[h].pinching) {
    record_.hand[h].cut = !found || g.pinch[h].down || g.pinch[h].called_off;
  }
  record_.hand[h].found = found;
  record_.hand[h].pinching = pinching;
  if (!asked) return;
  out->flags |= (pinching ? kIdtrPinching : 0) | (record_.hand[h].cut ? kIdtrPinchCutOff : 0);
  out->found = record_.hand[h].times_found;
  out->pinches = record_.hand[h].pinches;
}

// A headset without the eyes' tracking, or whose wearer has not allowed it: the head points, as for 'IXNI'.
static void record_head_gaze(IdtrGaze* out) {
  if (!g.full.head_looks) return;
  const XroomPose head = g.full.head;
  const XrayV3 along = xray_rotate(head.turn, xray_v3(0, 0, -1));
  out->flags = kIdtrOrientationValid | kIdtrPositionValid | kIdtrOrientationTracked | kIdtrPositionTracked;
  out->origin[0] = head.at.x, out->origin[1] = head.at.y, out->origin[2] = head.at.z;
  out->direction[0] = along.x, out->direction[1] = along.y, out->direction[2] = along.z;
}

static void record_gaze(IdtrGaze* out, XroomPose local, XrTime time) {
  if (!g.gaze || !g.focused) return;
  XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
  gi.action = g.gaze;
  XrActionStatePose st = {XR_TYPE_ACTION_STATE_POSE};
  if (xrGetActionStatePose(g.session, &gi, &st) != XR_SUCCESS || !st.isActive) return;
  XrEyeGazeSampleTimeEXT sample = {XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT};
  XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
  loc.next = &sample;
  if (XR_FAILED(xrLocateSpace(g.gaze_space, g.local, time, &loc))) return;
  IdtrPose pose;
  out->flags = record_pose(local, loc.locationFlags, &loc.pose, &pose);
  if (!out->flags) return;
  memcpy(out->origin, pose.position, sizeof out->origin);
  if (out->flags & kIdtrOrientationValid) {
    const float* q = pose.orientation;
    const XrayV3 along = xray_rotate((XrayQuat){q[0], q[1], q[2], q[3]}, xray_v3(0, 0, -1));
    out->direction[0] = along.x, out->direction[1] = along.y, out->direction[2] = along.z;
  }
  const int64_t at = sample.time > 0 ? xr_to_mono(sample.time) : 0;
  out->sample_ns = at > 0 ? (uint64_t)at : 0;
}

static bool call_java_tracking(JNIEnv* env, jobject buffer, bool last) {
  if (!env || !g.host || !g.on_tracking || !buffer) return false;
  const bool taken = (*env)->CallStaticBooleanMethod(env, g.host, g.on_tracking, buffer, (jboolean)last);
  if ((*env)->ExceptionCheck(env)) return (*env)->ExceptionClear(env), false;
  return taken;
}

static IdtrRecord* record_new(uint32_t kinds) {
  IdtrRecord* r = &record_.record;
  memset(r, 0, sizeof *r);
  r->magic = kIdtrMagic;
  r->version = kIdtrVersion;
  r->size = sizeof *r;
  r->kinds = kinds;
  r->number = ++record_.number;
  r->room = record_.room;
  r->made_ns = (uint64_t)mono_ns();
  return r;
}

#define RECORD_GAZE_OLD 100000000  // ns
static void record_report(int64_t now) {
  if (now - record_.since_ns < 5000000000LL) return;
  if (record_.since_ns && record_.taken + record_.refused)
    LOGI("tracking for visionOS: %.1f records a second, %llu not taken; the head normal in %llu, limited %llu, lost %llu; "
         "with the left hand %llu, the right %llu, the gaze %llu, of them %llu over %d ms old and %llu of no known age",
         record_.taken * 1e9 / (now - record_.since_ns), (unsigned long long)record_.refused,
         (unsigned long long)record_.with_state[kIdtrStateNormal], (unsigned long long)record_.with_state[kIdtrStateLimited],
         (unsigned long long)record_.with_state[kIdtrStateLost], (unsigned long long)record_.with_hand[0],
         (unsigned long long)record_.with_hand[1], (unsigned long long)record_.with_gaze,
         (unsigned long long)record_.old_gaze, RECORD_GAZE_OLD / 1000000, (unsigned long long)record_.untold_gaze);
  record_.taken = record_.refused = record_.with_hand[0] = record_.with_hand[1] = record_.with_gaze = 0;
  record_.old_gaze = record_.untold_gaze = 0;
  memset(record_.with_state, 0, sizeof record_.with_state);
  record_.since_ns = now;
}

static uint32_t record_worn_flags(void) {
  return record_.worn_known ? kIdtrWornKnown | (record_.worn ? kIdtrWorn : 0) : 0;
}

// Beside the records without a gaze: those whose sample was old when they were made (RECORD_GAZE_OLD), and those of a
// runtime that did not tell its time.
static void record_count_gaze(const IdtrRecord* r) {
  if (!(r->gaze.flags & kIdtrOrientationValid)) return;
  ++record_.with_gaze;
  if (!r->gaze.sample_ns) ++record_.untold_gaze;
  else if (r->made_ns > r->gaze.sample_ns + RECORD_GAZE_OLD) ++record_.old_gaze;
}

// The last one for now: nothing of the head, the hands or the gaze is known from here on. It says whether the headset is worn, too: as it is taken off the session may stop before another
// frame would. told: it is sent for that alone, by a session that sends none.
static void record_last(JNIEnv* env, bool told) {
  motion_shows(false);
  if (record_.sends || (told && atomic_load(&g.tracking_wanted))) {
    IdtrRecord* r = record_new(kIdtrHead);
    r->flags = kIdtrLast | record_worn_flags();
    r->state = kIdtrStateLost;
    r->time_ns = r->made_ns;
    call_java_tracking(env, record_.buffer, true);
    LOGI("tracking for visionOS: ended");
  }
  record_.sends = false;
  memset(&record_.record, 0, sizeof record_.record);
}
static void record_end(JNIEnv* env) { record_last(env, false); }

// One frame, once the head's pose and the natural input are out. alone: the head and no more, for the frame
// is the gaze check's.
static void record_frame(JNIEnv* env, const XrFrameState* fs, bool alone) {
  struct Full* u = &g.full;
  const XrTime time = fs->predictedDisplayTime;
  // Where the jump has not gone out with a head's pose yet, ikernel has the old room: nothing in the new one
  // may reach it before.
  const bool between = u->jump && time >= u->jump_at;
  if (record_.jumps && time >= record_.jumps_at && !between) {
    record_.jumps = false;
    motion_goes_on(++record_.room, record_.jumps_at);
  }
  const uint32_t kinds = (uint32_t)atomic_load(&g.tracking_wanted) & (kIdtrHead | kIdtrHands | kIdtrGaze);
  if (!u->two_eyes) return record_end(env);
  motion_shows(true);
  if (!kinds) {  // ikernel has forgotten all of it by itself
    if (record_.sends) LOGI("tracking for visionOS: nobody asks any more");
    record_.sends = false;
    for (int h = 0; h < kHands; ++h) record_.hand[h].found = record_.hand[h].pinching = false;
    return;
  }
  IdtrRecord* r = record_new(kinds | kIdtrHead);
  const int64_t at = xr_to_mono(time);
  r->time_ns = at > 0 ? (uint64_t)at : r->made_ns;
  r->display_rate = fs->predictedDisplayPeriod > 0 ? (float)(1e9 / fs->predictedDisplayPeriod) : 0;
  r->flags = record_worn_flags();
  const XroomPose local = xroom_local(&u->room, time);
  if (!between) record_head(r, local, time);
  r->state = record_state(r->head_flags);
  const bool more = !alone && !between && !g.wearer.off;  // taken off: the head alone, which the picture needs
  for (int h = 0; h < kHands; ++h) {
    record_hand(&r->hands[h], h, local, time, more && kinds & kIdtrHands);
    record_.with_hand[h] += r->hands[h].flags & kIdtrHandTracked ? 1 : 0;
  }
  if (more && kinds & kIdtrGaze) {
    record_gaze(&r->gaze, local, time);
    if (!r->gaze.flags) record_head_gaze(&r->gaze);
  }
  record_count_gaze(r);
  ++record_.with_state[r->state];
  if (!record_.sends)
    LOGI("tracking for visionOS: begins with the head%s%s", kinds & kIdtrHands ? ", the hands" : "",
         kinds & kIdtrGaze ? ", the gaze" : "");
  record_.sends = true;
  call_java_tracking(env, record_.buffer, false) ? ++record_.taken : ++record_.refused;
  record_report(mono_ns());
}
