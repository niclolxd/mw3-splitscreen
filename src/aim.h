// Turning the view with the stick, and the aim assist, by the rules and numbers of the console game (measured there; the
// PC game has the target lists and the stick curves, but nothing that uses them). Same for both players:
//  - turning: the stick's curve, 260 x 90 degrees a second from the hip and 90 x 55 aiming, reached at 1200 degrees a second squared
//  - slower turning while an enemy is close to the crosshair and in the gun's range
//  - lock-on: while a stick is used, the view follows the enemy by six tenths of how fast it moves past the player
//  - auto aim: starting to aim swings the view onto the enemy nearest to the crosshair. Off (kAutoAim): it felt like a jerk in play
//  - knife: the view turns to the enemy it is going for
constexpr bool kAutoAim = false;
struct AimTarget {
  int ent;
  float mins[2], maxs[2];  // as seen: -1..1 across the player's picture
  float at[3];             // the point aimed at, in the world
  float velocity[3];
  float distSq, cross;     // to the player squared; to the crosshair squared
};
struct AimView {
  const float* eye;
  float angles[2], axis[9];  // pitch, yaw; forward, left, up
  float tanX, tanY, zoom;    // zoom: how wide the view is against the normal one, less than 1 in a sight
};
struct AimState {
  float rate[2] = {};           // turning now, degrees a second (pitch, yaw)
  bool adsHeld = false, autoOn = false;
  int autoEnt = 0x7ff, meleeEnt = 0x7ff, lockEnt = 0x7ff, melee = 0;  // melee 1: found somebody, 2: the knife is on its way
  float now[2] = {}, to[2] = {};  // auto aim: where the view is and goes
  float meleeNow[2] = {}, meleeTo[2] = {};
  bool knifeHeld = false;
  uint8_t chargeDist = 0;       // for the command: how far the knife's step may go, and where
  float chargeYaw = 0, chargeLeft = 0;
} g_aim[2];

float aim_curve(float x) {  // aim_assist/view_input_3.graph, the one the console uses
  static const float k[][2] = {{0, 0}, {.1242f, .0423f}, {.2238f, .0885f}, {.3210f, .1553f}, {.4118f, .2419f}, {.5116f, .3508f}, {1, 1}};
  for (int i = 1; i < 7; i++)
    if (x <= k[i][0]) return k[i - 1][1] + (k[i][1] - k[i - 1][1]) * (x - k[i - 1][0]) / (k[i][0] - k[i - 1][0]);
  return 1;
}
float aim_track(float to, float now, float dt) {  // forty times the way left a second
  const float diff = norm180(to - now), step = diff * 40.f * dt;
  return fabsf(diff) > 0.001f && fabsf(step) <= fabsf(diff) ? norm180(now + step) : norm180(to);
}
void aim_angles(const float* from, const float* to, float out[2]) {
  const float x = to[0] - from[0], y = to[1] - from[1], z = to[2] - from[2];
  out[0] = -atan2f(z, sqrtf(x * x + y * y)) * 57.29578f, out[1] = atan2f(y, x) * 57.29578f;
}
void aim_axis(float pitch, float yaw, float axis[9]) {
  const float p = pitch / 57.29578f, y = yaw / 57.29578f, sp = sinf(p), cp = cosf(p), sy = sinf(y), cy = cosf(y);
  const float a[9] = {cp * cy, cp * sy, -sp, -sy, cy, 0, sp * cy, sp * sy, cp};
  memcpy(axis, a, sizeof a);
}
// The point of a soldier the console aims at: a tag of the body as it is drawn now.
bool aim_point(int ent, float out[3]) {
  const uintptr_t cent = 0x14054ea00 + uintptr_t(ent) * 0x1a8;
  const uintptr_t obj = reinterpret_cast<uintptr_t(__fastcall*)(int, int)>(va(0x140246870))(at<uint16_t>(cent + 0x160), 0);
  return obj && reinterpret_cast<int(__fastcall*)(uintptr_t, uintptr_t, uint32_t, float*)>(va(0x1400403f0))(va(cent), obj, at<uint16_t>(0x1413b8284), out);
}
bool aim_soldier(int ent) { return at<uint8_t>(0x140f57cf0 + uintptr_t(ent) * 0x2a0) == 0xd; }

// The enemies the server lists for this player (0x2c bytes each at 0x1404dad90 + player * 0x210c: entity, distance squared,
// middle and half size of its box, velocity; the count follows 0x40 of them), as they are seen; nearest to the crosshair first.
int aim_targets(int player, const AimView& v, AimTarget* out) {
  const uintptr_t list = 0x1404dad90 + uintptr_t(player) * 0x210c;
  const int count = at<int>(0x1404db890 + uintptr_t(player) * 0x210c);
  int n = 0;
  for (int i = 0; i < count && i < 64; i++) {
    const uintptr_t e = list + uintptr_t(i) * 0x2c;
    const int ent = at<int>(e);
    if (ent < 2 || ent >= 0x7fe) continue;
    const uintptr_t cent = 0x14054ea00 + uintptr_t(ent) * 0x1a8;
    if (!(at<uint8_t>(cent + 0x18c) & 1)) continue;
    const float* origin = reinterpret_cast<const float*>(va(cent + 0x18));
    const float* box = reinterpret_cast<const float*>(va(e + 8));
    float body[9];
    aim_axis(aim_soldier(ent) ? 0 : at<float>(cent + 0x24), at<float>(cent + 0x28), body);
    AimTarget t{};
    t.mins[0] = t.mins[1] = 1e9f, t.maxs[0] = t.maxs[1] = -1e9f;
    for (int c = 0; c < 8; c++) {
      const float p[3] = {box[0] + (c & 1 ? box[3] : -box[3]), box[1] + (c & 2 ? box[4] : -box[4]), box[2] + (c & 4 ? box[5] : -box[5])};
      float d[3], s[3] = {};
      for (int k = 0; k < 3; k++) d[k] = origin[k] + p[0] * body[k] + p[1] * body[3 + k] + p[2] * body[6 + k] - v.eye[k];
      for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) s[r] += d[k] * v.axis[r * 3 + k];
      if (s[0] <= 0) continue;
      const float x = -s[1] / s[0] / v.tanX, y = -s[2] / s[0] / v.tanY;
      t.mins[0] = fminf(t.mins[0], x), t.maxs[0] = fmaxf(t.maxs[0], x);
      t.mins[1] = fminf(t.mins[1], y), t.maxs[1] = fmaxf(t.maxs[1], y);
    }
    bool seen = true;
    for (int k = 0; k < 2; k++) {
      seen &= t.mins[k] < t.maxs[k] && t.mins[k] <= 1 && t.maxs[k] >= -1;
      t.mins[k] = fmaxf(-1, fminf(1, t.mins[k])), t.maxs[k] = fmaxf(-1, fminf(1, t.maxs[k]));
    }
    if (!seen) continue;
    if (!aim_soldier(ent)) for (int k = 0; k < 3; k++) t.at[k] = origin[k] + box[k];
    else if (!aim_point(ent, t.at)) continue;
    t.ent = ent;
    t.distSq = at<float>(e + 4);
    memcpy(t.velocity, box + 6, sizeof t.velocity);
    const float mx = (t.mins[0] + t.maxs[0]) / 2, my = (t.mins[1] + t.maxs[1]) / 2;
    t.cross = mx * mx + my * my;
    int at = n++;
    for (; at > 0 && out[at - 1].cross > t.cross; at--) out[at] = out[at - 1];
    out[at] = t;
  }
  return n;
}
// The zones around the crosshair, in units of a 480 lines high picture as in the console's settings; w, h half their size.
// The two that are for swinging the view keep their angle in a sight, the others shrink with it.
const AimTarget* aim_find(const AimTarget* list, int n, const AimView& v, float range, float w, float h, bool keep, int first = 0x7ff) {
  const float unit = fminf(v.tanX, v.tanY) / 480.f / (keep ? v.zoom : 1.f), x = w * unit / v.tanX, y = h * unit / v.tanY;
  auto in = [&](const AimTarget& t) {
    return t.distSq <= range * range && x >= t.mins[0] && t.maxs[0] >= -x && y >= t.mins[1] && t.maxs[1] >= -y;
  };
  for (int i = 0; first != 0x7ff && i < n; i++)
    if (list[i].ent == first && in(list[i])) return &list[i];
  for (int i = 0; i < n; i++)
    if (in(list[i])) return &list[i];
  return nullptr;
}
const AimTarget* aim_same(const AimTarget* list, int n, int ent) {
  for (int i = 0; i < n; i++)
    if (list[i].ent == ent) return &list[i];
  return nullptr;
}

#ifdef MW3SS_TEST
DWORD g_aimLogTo = 0;  // "!aimlog MS"
#endif
// Called for every picture. x, y: the stick, right and up, 0..1 beyond its dead zone; side: the other stick, sideways.
// turn: what to add to the view (pitch, yaw), degrees. ps: the player's state; gun: the mounted one they are behind, or -1.
// The knife is for player 2 only: the PC game still does that itself for player 1.
void aim_frame(int player, uintptr_t ps, const AimView& v, bool assist, float x, float y, float side, bool aiming, bool knife,
               int gun, float sens, float dt, float turn[2]) {
  AimState& s = g_aim[player];
  if ((s.chargeLeft -= dt) <= 0) s.chargeDist = 0;
  const bool mounted = gun >= 0;
  const uint32_t weapon = mounted ? uint32_t(gun) : at<uint32_t>(ps + 0x330) & 0xff, flags = at<uint32_t>(ps + 0x334);
  const uintptr_t def = weapon ? at<uintptr_t>(0x1404e8e60 + uintptr_t(weapon & 0xff) * 8) : 0;
  const int doing = at<int>(ps + 0x20c);  // what the gun is doing
  const float ads = mounted ? (aiming ? 1.f : 0.f) : at<float>(ps + 0x338);
  const bool offhand = (flags & 2) != 0, driven = (at<uint32_t>(ps + 0x14) & 4) != 0;
  static AimTarget list[64];
  const int n = assist && def && !driven ? aim_targets(player, v, list) : 0;
  const float reach = def ? at<float>(def + 0x524) * (1 - ads) + at<float>(def + 0x528) * ads : 0;

  // turning
  float slow[2] = {1, 1};
  if (n && doing != 0x1a && doing != 0x1b && aim_find(list, n, v, reach, 90, 90, false)) {
    slow[0] = slow[1] = 0.4f + 0.1f * ads;
    if (offhand) slow[0] = 1;
  }
  const float push = sqrtf(x * x + y * y), curve = aim_curve(push > 1 ? 1.f : push);
  float axis[2] = {-y * curve, -x * curve};
  const float ap = fabsf(axis[0]), ay = fabsf(axis[1]);
  if (ap <= ay) axis[0] *= 1 - (ay - ap);
  else axis[1] *= 1 - (ap - ay);
  if (s.melee == 2) axis[0] = axis[1] = 0;
  const float most[2] = {90 - 35 * ads, 260 - 170 * ads};
  for (int k = 0; k < 2; k++) {
    const float want = fabsf(axis[k]) * most[k] * v.zoom * slow[k] * sens;
    s.rate[k] = want > s.rate[k] ? fminf(want, s.rate[k] + 1200 * sens * dt) : want;
    turn[k] = axis[k] < 0 ? -s.rate[k] * dt : s.rate[k] * dt;
  }

  // auto aim
  if (!aiming) s.adsHeld = false;
  if (!kAutoAim || !assist || !def || mounted || driven || !aiming || at<int>(ps + 0x350) == 1 || at<int>(def + 0x54) == 4) {
    s.autoOn = false;
  } else {
    if (!s.adsHeld) {
      s.adsHeld = true;
      if (doing < 8 || doing > 12)  // not while reloading
        if (const AimTarget* t = aim_find(list, n, v, at<float>(def + 0x520), 160, 120, true)) {
          s.autoOn = true, s.autoEnt = t->ent;
          for (int k = 0; k < 2; k++) s.now[k] = v.angles[k];
          aim_angles(v.eye, t->at, s.to);
        }
    }
    if (s.autoOn) {
      const AimTarget* t = aim_same(list, n, s.autoEnt);
      if (ads < 1 && t) aim_angles(v.eye, t->at, s.to);
      if (ads >= 1 || t) {
        float moved = 0;
        for (int k = 0; k < 2; k++) {
          const float next = aim_track(s.to[k], s.now[k], dt), by = norm180(next - s.now[k]);
          s.now[k] = next, turn[k] += by, moved = fmaxf(moved, fabsf(by));
        }
        if (moved < 0.001f) s.autoOn = false;
      } else {
        s.autoOn = false;
      }
    }
  }

  // knife
  const bool knifeNow = knife && !s.knifeHeld;
  s.knifeHeld = knife;
  if (!player || !assist || !def || mounted || driven || doing == 0x1a || doing == 0x1b) {
    s.melee = 0;
  } else {
    if (knifeNow && s.melee != 2) {
      const AimTarget* t = aim_find(list, n, v, at<uint32_t>(ps + 0x4b0) >> 18 & 1 ? 192.f : 128.f, 320, 240, true);
      s.melee = t ? 1 : 0;
      if (t) {
        s.meleeEnt = t->ent;
        for (int k = 0; k < 2; k++) s.meleeNow[k] = v.angles[k];
        float a[2];
        aim_angles(v.eye, t->at, a);
        const float gap = at<uint32_t>(ps + 0xc) & 1 ? 0 : sqrtf(t->distSq) - 30;  // no step while lying down
        s.chargeDist = uint8_t(gap > 255 ? 255 : gap > 0 ? gap : 0), s.chargeYaw = a[1], s.chargeLeft = 0.3f;  // until the server has begun it
      }
    }
    if (s.melee == 1 && doing == 0xd) s.melee = 2;
    if (s.melee == 2) {
      float at3[3];
      const AimTarget* t = aim_same(list, n, s.meleeEnt);
      const bool there = t || (aim_soldier(s.meleeEnt) && aim_point(s.meleeEnt, at3));
      if ((doing == 0xd || doing == 0xf) && there) {
        aim_angles(v.eye, t ? t->at : at3, s.meleeTo);
        const float next[2] = {aim_track(s.meleeTo[0], s.meleeNow[0], dt), aim_track(s.meleeTo[1], s.meleeNow[1], dt)};
        const float by = norm180(next[1] - s.meleeNow[1]);
        if (fabsf(by) <= 45) {
          turn[0] += norm180(next[0] - s.meleeNow[0]), turn[1] += by;
          memcpy(s.meleeNow, next, sizeof next);
        }
      } else {
        s.melee = 0;
      }
    }
  }

  // lock-on
  const int before = s.lockEnt;
  s.lockEnt = 0x7ff;
  if (n && !offhand && !s.autoOn && s.melee != 2 && (fabsf(x) >= 0.05f || fabsf(y) >= 0.05f || fabsf(side) >= 0.05f)) {
    if (const AimTarget* t = aim_find(list, n, v, reach, 90, 90, false, before); t && t->distSq > 0) {
      s.lockEnt = t->ent;
      const float k = 180 * 0.6f / (sqrtf(t->distSq) * 3.14159265f) * dt;
      float left = 0, up = 0;
      for (int i = 0; i < 3; i++) {
        const float past = t->velocity[i] - at<float>(ps + 0x28 + i * 4);
        left += past * v.axis[3 + i], up += past * v.axis[6 + i];
      }
      turn[0] -= up * k, turn[1] += left * k;
    }
  }
#ifdef MW3SS_TEST
  if (int(g_aimLogTo - GetTickCount()) > 0) {
    float off[2] = {}, a[2];
    if (n) {
      aim_angles(v.eye, list[0].at, a);
      for (int k = 0; k < 2; k++) off[k] = norm180(a[k] - v.angles[k]);
    }
    logf("aim %d: dt %.4f n %d near %d dist %.0f off %.2f %.2f slow %.2f rate %.1f %.1f turn %.3f %.3f auto %d lock %d melee %d charge %d doing %d ads %.2f zoom %.2f reach %.0f", player + 1, dt, n, n ? list[0].ent : -1,
         n ? sqrtf(list[0].distSq) : 0.f, off[0], off[1], slow[1], s.rate[0], s.rate[1], turn[0], turn[1], s.autoOn, s.lockEnt == 0x7ff ? -1 : s.lockEnt, s.melee, s.chargeDist, doing, ads, v.zoom, reach);
  }
#endif
}
