// BodyKit - Body Shape and Live Gain: Jason's and Lucia's body sliders, body size, face shape,
// BodyKit is GPL-3.0-or-later. This file is Kerosene's bodyshape.cpp (MIT, ACDevkit and the Kerosene contributors,
// github.com/ACDevkit/Kerosene), taken whole and extended with Live Gain and Saved Shapes. Kerosene's own notes follow;
// "Kerosene" in them means the code this came from.
//
// Kerosene - Body Shape (0.10.0, Wardrobe > Body Shape): Jason's and Lucia's body sliders, body size, face shape,
// clothes fit and bounce.
//
// Credits. How all of this is done comes from the Modmee Character Editor by Modmee
// (github.com/Modmee/modmee-character-editor, GPL-3.0-or-later), used with its author's permission; Kerosene's code here
// is its own, written from that method. Modmee is built on the research and data of KLVS and Z-ROX (GPL-3.0-or-later),
// whose notice asks every work made from it to credit "KLVS and Z-ROX": the body-control store chain, the setter and
// the bone look-up are theirs. The game's own names of its body controls come from SixNG by holdmysocks, the library
// behind OpenVI by TheoBIET (GPL-3.0).
//
// How (game build 1.0.2.1 only; every routine's first bytes below were checked against game_scarlett_master.exe 1.0.2.1,
// PE timestamp 1794606036, before any code was written):
//   Body controls. A ped's body is shaped by named controls (fat and muscle per body part, breasts, hips...), each a
//   float in a parameter store. The store: the ped's ECS id (+0x9C) -> entity (0x04D9FA40) -> component slots picked
//   by three type indices (globals 0x0ABC3B18, 0x099A9FE8, 0x0A95DF30) -> store. Its controls: +0x20 a list of
//   12-byte entries {id, type, .., slot u16 at +0xA}, +0x50 their count, +0x68 the values by slot; body controls have
//   type 0x2DEEFADD. The game's setter 0x04F95310 (store, id, value) writes one. Many controls have a "more" and a
//   "less" input; one slider here drives both. Values are written on top of the character's own (read once, kept in
//   bodyshape.ini), and written again whenever the game puts its own back; a control the game keeps setting (one its
//   animation drives) is left to the game.
//   Size. Rows 1 and 2 of the ped's entity matrix (+0x40) hold "size - 1" in their spare w slots (+0x1C, +0x2C), and so
//   do three more matrices the ped owns (+0x28 -> +0x160 and +0x1E0, +0x38 -> +0x50). The game puts them back, so they
//   are held every frame. Never below the character's own size (Lucia 0.942).
//   Pose hook. The game poses a skeleton from an animation frame in one routine (0x04DA5740, three register
//   arguments, no stack arguments). Its first 19 bytes (eight pushes and a sub rsp) are replaced by a jump to a small
//   stub that runs them, the rest of the routine, then calls Kerosene with the skeleton. The stub lives in its own page
//   that is never freed, so a game thread can never fall into freed memory; an Insert reload or Unload only clears the
//   callback (and waits until no thread is inside it). The code is written while every other thread is suspended and
//   none is inside those bytes. In the callback, bone offsets go on top of the game's own pose, and the skeleton's
//   object-space transforms are rebuilt (0x04DA4DB0):
//     face shape   head bones moved and scaled (bone index 0x000746E0, world position 0x04FB4F10 and rotation
//                  0x05129280 to steer by the head's own directions);
//     bounce       breast and butt bones on a damped spring that follows the body;
//     clothes fit  a garment's own bones (gm_*) moved outward or inward from the body bone they hang on; build: upper
//                  arms and forearms lengthened along their own line;
//     standing     a body taller than the character's own would stand on bent knees (the game holds the hips at the
//                  rig's height): the root is lifted and the legs straightened so the feet stay where they were. The
//                  frame the skeleton was posed from is read from the pose job's registers (rsi, rdi at the call at
//                  0x048AB43B), and two more hooks of the same kind (the copy job 0x048ADB00, the pose job 0x048AB3F0)
//                  carry the lift into the copies hair, lashes and cloth are worked out from.
// What keeps it safe:
//   - Jason and Lucia only, never a model you became in Model Changer: adult bodies only. Size never goes below the character's
//     own, head and eye growth are capped, the game's head-scale control is never offered.
//   - game build 1.0.2.1 only (build stamp, image size, every routine's first bytes); a routine another mod already
//     changed is left alone, and only what needs it is switched off;
//   - every read and write of game memory and every game call is under SEH; a fault switches that part off for the
//     session and says so;
//   - nothing is written while every slider is at its start; Unload Kerosene puts the character's own body back.
#include "bk.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <cstring>
#include <map>
#include <set>

#if defined(_WIN32) && defined(_MSC_VER)
#include <intrin.h>
#include <tlhelp32.h>
#endif

namespace bodyshape {
namespace {

// ============================================================================================
//  What the sliders are
// ============================================================================================
enum Group { G_CHEST, G_BELLY, G_HIPS, G_LEGS, G_ARMS, G_BACK, G_COUNT };
const char* const kGroupName[G_COUNT] = {"Chest", "Belly & Waist", "Hips & Butt", "Legs", "Arms & Shoulders", "Back & Neck"};
const char* const kGroupDesc[G_COUNT] = {
    "Chest fat and muscle, breast size, height, spacing and roundness, cleavage, chest height.",
    "Belly fat, muscle and roundness, love handles.",
    "Hip fat, muscle, width and height; butt fat, muscle and size.",
    "Thigh and calf fat and muscle.",
    "Shoulder, upper arm and forearm fat and muscle, biceps, triceps.",
    "Back fat and muscle, neck fat and muscle."};

// kind 0: a shape control; 1: fat (Body Fat moves it with the rest); 2: muscle (Body Muscle moves it with the rest).
// more / less: the game's control ids for values above and below the character's own (less 0: one input only).
struct Control { const char* key; const char* label; int group; uint32_t more, less; int kind; };
const Control kControls[] = {
    {"chest_fat", "Chest Fat", G_CHEST, 0xFBC18785u, 0x47164EB7u, 1},
    {"chest_muscle", "Chest Muscle", G_CHEST, 0xF8CA1901u, 0, 2},
    {"breast_size", "Breast Size", G_CHEST, 0x377B0101u, 0x48F90678u, 0},
    {"breast_height", "Breast Height", G_CHEST, 0xF9BC636Eu, 0x12B6DD5Fu, 0},
    {"breast_spacing", "Breast Spacing", G_CHEST, 0xB3E7142Fu, 0x36C800C8u, 0},
    {"breast_round", "Breast Roundness", G_CHEST, 0x8A7D0C78u, 0xB2EFCB7Fu, 0},
    {"cleavage", "Cleavage", G_CHEST, 0xF9DC7B4Cu, 0xC7717EDFu, 0},
    {"chest_height", "Chest Height", G_CHEST, 0xA064C82Bu, 0x9B89A2B0u, 0},
    {"belly_fat", "Belly Fat", G_BELLY, 0xEFC858C0u, 0x74A5940Eu, 1},
    {"belly_muscle", "Belly Muscle", G_BELLY, 0x860A629Au, 0, 2},
    {"belly_round", "Belly Roundness", G_BELLY, 0xA1AEDE2Au, 0, 0},
    {"love_handles", "Love Handles", G_BELLY, 0xB0C81E7Fu, 0x9FFEC641u, 1},
    {"love_handles_muscle", "Love Handles Muscle", G_BELLY, 0x3F088CD7u, 0, 2},
    {"hip_fat", "Hip Fat", G_HIPS, 0x0978BF99u, 0x596B89F1u, 1},
    {"hip_muscle", "Hip Muscle", G_HIPS, 0xFC1AAED3u, 0, 2},
    {"hip_width", "Hip Width", G_HIPS, 0x6C83D62Bu, 0, 0},
    {"hip_height", "Hip Height", G_HIPS, 0xA64A2B22u, 0xEE16A69Cu, 0},
    {"butt_fat", "Butt Fat", G_HIPS, 0xB65F7951u, 0x1D70BFC2u, 1},
    {"butt_muscle", "Butt Muscle", G_HIPS, 0x2267FEEBu, 0, 2},
    {"butt_size", "Butt Size", G_HIPS, 0x5A502AE2u, 0, 0},
    {"thigh_fat", "Thigh Fat", G_LEGS, 0x525A6395u, 0x7636CA63u, 1},
    {"thigh_muscle", "Thigh Muscle", G_LEGS, 0x9E37DC2Eu, 0, 2},
    {"calf_fat", "Calf Fat", G_LEGS, 0x4C92B04Au, 0xB3925C52u, 1},
    {"calf_muscle", "Calf Muscle", G_LEGS, 0x798AA11Fu, 0, 2},
    {"shoulder_fat", "Shoulder Fat", G_ARMS, 0x6D8264CAu, 0xFB039566u, 1},
    {"shoulder_muscle", "Shoulder Muscle", G_ARMS, 0xAB82DA7Bu, 0, 2},
    {"upper_arm_fat", "Upper Arm Fat", G_ARMS, 0xC8A41369u, 0x5A7029E5u, 1},
    {"upper_arm_muscle", "Upper Arm Muscle", G_ARMS, 0x37657A6Bu, 0, 2},
    {"biceps", "Biceps", G_ARMS, 0xC0FD5915u, 0, 2},
    {"triceps", "Triceps", G_ARMS, 0xA981E727u, 0, 2},
    {"forearm_fat", "Forearm Fat", G_ARMS, 0x7E5F130Bu, 0x49C5AC98u, 1},
    {"forearm_muscle", "Forearm Muscle", G_ARMS, 0x33C4E1EAu, 0, 2},
    {"back_fat", "Back Fat", G_BACK, 0x722B3991u, 0xE79422CFu, 1},
    {"back_muscle", "Back Muscle", G_BACK, 0x083E8443u, 0, 2},
    {"neck_fat", "Neck Fat", G_BACK, 0x334633C1u, 0xEFC4DBFFu, 1},
    {"neck_muscle", "Neck Muscle", G_BACK, 0x97D111CFu, 0, 2},
};
constexpr int NC = int(sizeof kControls / sizeof kControls[0]);
constexpr float kCtlMin = -0.5f, kCtlMax = 1.5f;    // a control's value is kept inside this
constexpr float kMaxSize = 1.25f;                   // the largest body size (the floor is the character's own)

// Face shape: head bones moved or scaled. Kinds: scale along the head's side / up / forward / all axes, move sideways
// (mirrored on the right), up, forward, back. lo / hi in the bone's units (scale share or metres). Adults only: the
// head and the eyes can only grow a little (0.10 and 0.12), and with the size floor no child-like proportions can be
// made. Don't widen these.
enum FaceKind { F_SIDE, F_UP, F_FWD, F_ALL, F_MSIDE, F_MUP, F_MFWD, F_MBACK };
struct FaceCtl { const char* key; const char* label; int section; const char* bone[2]; int kind; float lo, hi; bool random; };
enum FaceSection { S_HEAD, S_JAW, S_CHEEKS, S_EYES, S_EARS, S_NECK, S_COUNT };
const char* const kFaceSection[S_COUNT] = {"Head", "Jaw & Chin", "Cheeks", "Eyes", "Ears", "Teeth & Neck"};
const FaceCtl kFace[] = {
    {"head_w", "Head Width", S_HEAD, {"bm_head", nullptr}, F_SIDE, -0.15f, 0.10f, true},
    {"head_h", "Head Height", S_HEAD, {"bm_head", nullptr}, F_UP, -0.15f, 0.10f, true},
    {"head_d", "Head Depth", S_HEAD, {"bm_head", nullptr}, F_FWD, -0.15f, 0.10f, true},
    {"occ", "Back of the Head", S_HEAD, {"bm_occipitalis", nullptr}, F_MBACK, -0.010f, 0.012f, true},
    {"jaw_s", "Jaw Size", S_JAW, {"fb_jaw", nullptr}, F_ALL, -0.12f, 0.12f, true},
    {"jaw_w", "Jaw Width", S_JAW, {"fb_jaw", nullptr}, F_SIDE, -0.25f, 0.25f, true},
    {"jaw_f", "Jaw Forward", S_JAW, {"fb_jaw", nullptr}, F_MFWD, -0.012f, 0.012f, true},
    {"jaw_u", "Jaw Height", S_JAW, {"fb_jaw", nullptr}, F_MUP, -0.012f, 0.012f, true},
    {"chin_s", "Chin Size", S_JAW, {"bm_chin", nullptr}, F_ALL, -0.30f, 0.30f, true},
    {"chin_w", "Chin Width", S_JAW, {"bm_chin", nullptr}, F_SIDE, -0.30f, 0.30f, true},
    {"chin_f", "Chin Forward", S_JAW, {"bm_chin", nullptr}, F_MFWD, -0.012f, 0.012f, true},
    {"chin_u", "Chin Height", S_JAW, {"bm_chin", nullptr}, F_MUP, -0.012f, 0.012f, true},
    {"cheek_s", "Cheek Fullness", S_CHEEKS, {"bm_l_cheek", "bm_r_cheek"}, F_ALL, -0.30f, 0.30f, true},
    {"cheek_o", "Cheeks Out", S_CHEEKS, {"bm_l_cheek", "bm_r_cheek"}, F_MSIDE, -0.010f, 0.010f, true},
    {"cheek_u", "Cheek Height", S_CHEEKS, {"bm_l_cheek", "bm_r_cheek"}, F_MUP, -0.010f, 0.010f, true},
    {"eye_s", "Eye Size", S_EYES, {"fb_l_eyeball", "fb_r_eyeball"}, F_ALL, -0.12f, 0.12f, true},
    {"eye_o", "Eye Spacing", S_EYES, {"fb_l_eyeball", "fb_r_eyeball"}, F_MSIDE, -0.004f, 0.004f, true},
    {"eye_u", "Eye Height", S_EYES, {"fb_l_eyeball", "fb_r_eyeball"}, F_MUP, -0.004f, 0.004f, true},
    {"eye_f", "Eye Depth", S_EYES, {"fb_l_eyeball", "fb_r_eyeball"}, F_MFWD, -0.004f, 0.004f, true},
    {"iris_s", "Iris Size", S_EYES, {"fb_l_iris", "fb_r_iris"}, F_ALL, -0.25f, 0.25f, false},
    {"pupil_s", "Pupil Size", S_EYES, {"fb_l_pupil", "fb_r_pupil"}, F_ALL, -0.50f, 0.80f, false},
    {"ear_s", "Ear Size", S_EARS, {"earrig_l_canal", "earrig_r_canal"}, F_ALL, -0.25f, 0.30f, true},
    {"ear_o", "Ears Out", S_EARS, {"earrig_l_canal", "earrig_r_canal"}, F_MSIDE, -0.008f, 0.008f, true},
    {"ear_u", "Ear Height", S_EARS, {"earrig_l_canal", "earrig_r_canal"}, F_MUP, -0.008f, 0.008f, true},
    {"ear_lobe", "Earlobe Size", S_EARS, {"earrig_l_lobe", "earrig_r_lobe"}, F_ALL, -0.40f, 0.60f, true},
    {"ear_top_u", "Ear Tips Height", S_EARS, {"earrig_l_top", "earrig_r_top"}, F_MUP, -0.006f, 0.008f, true},
    {"ear_top_o", "Ear Tips Out", S_EARS, {"earrig_l_top", "earrig_r_top"}, F_MSIDE, -0.006f, 0.008f, true},
    {"teeth_s", "Teeth Size", S_NECK, {"fb_teeth_root_top", "fb_teeth_root_bot"}, F_ALL, -0.12f, 0.15f, false},
    {"throat", "Throat", S_NECK, {"bm_throat2", nullptr}, F_MFWD, -0.008f, 0.010f, true},
    {"neck_w", "Neck Sides", S_NECK, {"bm_l_mastoid2", "bm_r_mastoid2"}, F_MSIDE, -0.008f, 0.010f, true},
};
constexpr int NF = int(sizeof kFace / sizeof kFace[0]);

// Clothes fit, in centimetres: a garment's own bones move outward (or inward) from the body. The last two move body
// bones along their own line (shoulder width, arm length), only longer.
struct FitCtl { const char* key; const char* label; const char* desc; float lo; };
const FitCtl kFit[] = {
    {"chest", "Clothes at the Chest", "Moves the clothes away from the body (or onto it) around the chest.", -6.f},
    {"waist", "Clothes at the Waist", "Around the waist and belly.", -6.f},
    {"hips", "Clothes at the Hips", "Around the hips and the butt.", -6.f},
    {"legs", "Clothes at the Legs", "Around the thighs and knees.", -6.f},
    {"shoulders", "Clothes at the Shoulders", "Around the shoulders and the neck.", -6.f},
    {"bust", "Bust of the Clothes", "The cups of a bra or a top's bust.", -6.f},
    {"shoulder_w", "Shoulder Width", "Each shoulder further out: the body and what's worn on it move together.", 0.f},
    {"arm_len", "Arm Length", "Longer arms: the body and what's worn on it move together.", 0.f},
};
constexpr int NFIT = int(sizeof kFit / sizeof kFit[0]);
constexpr int kFitAxial = 6;     // groups from here on move along the bone
constexpr float kFitHi = 10.f;   // centimetres
struct FitBone { const char* name; int grp; };
const FitBone kFitBones[] = {
    {"gm_bra_c_spine4_c", 5}, {"gm_bra_l_breast01_c", 5}, {"gm_bra_l_breast02_c", 5}, {"gm_bra_l_breast02_i", 5},
    {"gm_bra_l_breast02_o", 5}, {"gm_bra_l_breast03_c", 5}, {"gm_bra_l_breast03_i", 5}, {"gm_bra_l_breast03_o", 5},
    {"gm_bra_l_breast04_c", 5}, {"gm_bra_l_breast04_i", 5}, {"gm_bra_l_strap01_c", 5}, {"gm_bra_r_breast01_c", 5},
    {"gm_bra_r_breast02_c", 5}, {"gm_bra_r_breast02_i", 5}, {"gm_bra_r_breast02_o", 5}, {"gm_bra_r_breast03_c", 5},
    {"gm_bra_r_breast03_i", 5}, {"gm_bra_r_breast03_o", 5}, {"gm_bra_r_breast04_c", 5}, {"gm_bra_r_breast04_i", 5},
    {"gm_bra_r_strap01_c", 5},
    {"gm_l01_c_pelvis_cb", 2}, {"gm_l01_c_pelvis_cf", 2}, {"gm_l01_c_pelvis_cm", 2}, {"gm_l01_c_pelvis_l", 2},
    {"gm_l01_c_pelvis_lb", 2}, {"gm_l01_c_pelvis_lf", 2}, {"gm_l01_c_pelvis_r", 2}, {"gm_l01_c_pelvis_rb", 2},
    {"gm_l01_c_pelvis_rf", 2},
    {"gm_l01_c_spine0_cb", 1}, {"gm_l01_c_spine0_cf", 1}, {"gm_l01_c_spine0_l", 1}, {"gm_l01_c_spine0_lb", 1},
    {"gm_l01_c_spine0_lf", 1}, {"gm_l01_c_spine0_r", 1}, {"gm_l01_c_spine0_rb", 1}, {"gm_l01_c_spine0_rf", 1},
    {"gm_l01_c_spine1_cb", 1}, {"gm_l01_c_spine1_cf", 1}, {"gm_l01_c_spine1_l", 1}, {"gm_l01_c_spine1_lb", 1},
    {"gm_l01_c_spine1_lf", 1}, {"gm_l01_c_spine1_r", 1}, {"gm_l01_c_spine1_rb", 1}, {"gm_l01_c_spine1_rf", 1},
    {"gm_l01_l_knee_cb", 3}, {"gm_l01_l_knee_cf", 3}, {"gm_l01_l_knee_i", 3}, {"gm_l01_l_knee_o", 3},
    {"gm_l01_l_thigh01_cb", 3}, {"gm_l01_l_thigh01_cf", 3}, {"gm_l01_l_thigh01_i", 3}, {"gm_l01_l_thigh01_o", 3},
    {"gm_l01_l_thigh02_cb", 3}, {"gm_l01_l_thigh02_cf", 3}, {"gm_l01_l_thigh02_i", 3}, {"gm_l01_l_thigh02_o", 3},
    {"gm_l01_l_thighbutt_cb", 2},
    {"gm_l01_r_knee_cb", 3}, {"gm_l01_r_knee_cf", 3}, {"gm_l01_r_knee_i", 3}, {"gm_l01_r_knee_o", 3},
    {"gm_l01_r_thigh01_cb", 3}, {"gm_l01_r_thigh01_cf", 3}, {"gm_l01_r_thigh01_i", 3}, {"gm_l01_r_thigh01_o", 3},
    {"gm_l01_r_thigh02_cb", 3}, {"gm_l01_r_thigh02_cf", 3}, {"gm_l01_r_thigh02_i", 3}, {"gm_l01_r_thigh02_o", 3},
    {"gm_l01_r_thighbutt_cb", 2},
    {"gm_u01_c_neck1_cb", 4}, {"gm_u01_c_neck1_cf", 4}, {"gm_u01_c_neck1_lb", 4}, {"gm_u01_c_neck1_lf", 4},
    {"gm_u01_c_neck1_rb", 4}, {"gm_u01_c_neck1_rf", 4},
    {"gm_u01_c_pelvis_cb", 2}, {"gm_u01_c_pelvis_cf", 2}, {"gm_u01_c_pelvis_l", 2}, {"gm_u01_c_pelvis_lb", 2},
    {"gm_u01_c_pelvis_lf", 2}, {"gm_u01_c_pelvis_r", 2}, {"gm_u01_c_pelvis_rb", 2}, {"gm_u01_c_pelvis_rf", 2},
    {"gm_u01_c_spine0_cb", 1}, {"gm_u01_c_spine0_cf", 1}, {"gm_u01_c_spine0_l", 1}, {"gm_u01_c_spine0_lb", 1},
    {"gm_u01_c_spine0_lf", 1}, {"gm_u01_c_spine0_r", 1}, {"gm_u01_c_spine0_rb", 1}, {"gm_u01_c_spine0_rf", 1},
    {"gm_u01_c_spine1_cb", 1}, {"gm_u01_c_spine1_cf", 1}, {"gm_u01_c_spine1_l", 1}, {"gm_u01_c_spine1_lb", 1},
    {"gm_u01_c_spine1_lf", 1}, {"gm_u01_c_spine1_r", 1}, {"gm_u01_c_spine1_rb", 1}, {"gm_u01_c_spine1_rf", 1},
    {"gm_u01_c_spine3_cb", 0}, {"gm_u01_c_spine3_cf", 0}, {"gm_u01_c_spine3_l", 0}, {"gm_u01_c_spine3_lb", 0},
    {"gm_u01_c_spine3_lf", 0}, {"gm_u01_c_spine3_r", 0}, {"gm_u01_c_spine3_rb", 0}, {"gm_u01_c_spine3_rf", 0},
    {"gm_u01_c_spine4_cb", 0}, {"gm_u01_c_spine4_cf", 0}, {"gm_u01_c_spine4_lb", 0}, {"gm_u01_c_spine4_lf", 0},
    {"gm_u01_c_spine4_rb", 0}, {"gm_u01_c_spine4_rf", 0},
    {"gm_u01_c_spine5_cb", 0}, {"gm_u01_c_spine5_cf", 0}, {"gm_u01_c_spine5_lb", 0}, {"gm_u01_c_spine5_lf", 0},
    {"gm_u01_c_spine5_rb", 0}, {"gm_u01_c_spine5_rf", 0},
    {"gm_u01_c_thigh01_cb", 3}, {"gm_u01_c_thigh01_cf", 3}, {"gm_u01_c_trap", 4},
    {"gm_u01_l_armpit", 0}, {"gm_u01_l_delt_b", 4}, {"gm_u01_l_delt_f", 4}, {"gm_u01_l_delt_o", 4},
    {"gm_u01_l_thigh01_cb", 3}, {"gm_u01_l_thigh01_cf", 3}, {"gm_u01_l_thigh01_o", 3}, {"gm_u01_l_trap", 4},
    {"gm_u01_r_armpit", 0}, {"gm_u01_r_delt_b", 4}, {"gm_u01_r_delt_f", 4}, {"gm_u01_r_delt_o", 4},
    {"gm_u01_r_thigh01_cb", 3}, {"gm_u01_r_thigh01_cf", 3}, {"gm_u01_r_thigh01_o", 3}, {"gm_u01_r_trap", 4},
    {"skel_l_upperarm", 6}, {"skel_r_upperarm", 6},
    {"skel_l_forearm", 7}, {"skel_r_forearm", 7}, {"skel_l_hand", 7}, {"skel_r_hand", 7},
};
constexpr int NFB = int(sizeof kFitBones / sizeof kFitBones[0]);

// Bounce: 0 is the game's own motion.
struct BounceCtl { const char* key; const char* label; const char* desc; float hi, def; };
const BounceCtl kBounce[] = {
    {"breast", "Breast Bounce", "Breasts swing on a spring that follows the body (0: the game's own motion). The bra and the top swing along.", 200.f, 0.f},
    {"butt", "Butt Bounce", "The butt swings on a spring that follows the body (0: the game's own motion). The clothes over it swing along.", 200.f, 0.f},
    {"soft", "Bounce Softness", "How slowly it swings: higher is softer and slower.", 100.f, 50.f},
    {"settle", "Bounce Settling", "How long it keeps swinging after a move: higher swings on for longer.", 100.f, 50.f},
};
const char* const kBounceBone[2][2] = {{"sec_l_full_breast", "sec_r_full_breast"}, {"bm_l_butt", "bm_r_butt"}};

// ============================================================================================
//  Each character's choices (Kerosene\bodyshape.ini)
// ============================================================================================
enum Who { JASON = 0, LUCIA = 1 };
constexpr uint32_t kJasonHash = 0x072B3FF4u, kLuciaHash = 0xD058819Fu;
struct Shape {
    float body[NC] = {};       // percent: + the "more" input, - the "less" input
    float size = 100.f;        // percent of the character's own size (never below 100)
    float face[NF] = {};       // percent of the control's range, -100 .. 100
    float fit[NFIT] = {};      // centimetres
    float bounce[4] = {0.f, 0.f, 50.f, 50.f};
    bool stand = true;         // a taller body stands on straight legs
    std::map<uint32_t, float> base;  // the character's own control values, read before anything was written
    float own = 0.f;           // the character's own size factor (0: not read yet)
    float armsOut = 0.f;       // 1.0.0: degrees hanging arms are held out (Live Gain, by the hips' weight); not saved
};
Shape g_s[2];
int g_who = -1;                // whose body is on screen now: JASON, LUCIA, or -1 (none: another model, no game)
Shape& cur() { return g_s[g_who == JASON ? JASON : LUCIA]; }
const char* whoKey(int w) { return w == JASON ? "jason" : "lucia"; }
const char* whoName(int w) { return w == JASON ? "Jason" : "Lucia"; }
bool g_loaded = false, g_dirtySave = false;
double g_saveAt = 0;
float g_macro[2] = {};         // the Body Fat and Body Muscle rows (an average, set from the controls when a page opens)
int g_root = -1, g_groupMenu[G_COUNT] = {}, g_faceMenu = -1, g_faceSect[S_COUNT] = {}, g_fitMenu = -1, g_bounceMenu = -1;
bool g_faceDirty = true, g_fitDirty = true, g_bounceDirty = true, g_bodyDirty = true;

std::wstring iniPath() { return util::dataDir() + L"bodyshape.ini"; }

void load() {
    if (g_loaded) return;
    g_loaded = true;
    util::Ini ini;
    if (!ini.load(iniPath())) return;
    for (int w = 0; w < 2; ++w) {
        Shape& s = g_s[w];
        const std::string p = std::string(whoKey(w)) + ".";
        for (int i = 0; i < NC; ++i) s.body[i] = std::min(150.f, std::max(-100.f, ini.getf(p + "body." + kControls[i].key, 0.f)));
        s.size = std::min(200.f, std::max(100.f, ini.getf(p + "size", 100.f)));
        for (int i = 0; i < NF; ++i) s.face[i] = std::min(100.f, std::max(-100.f, ini.getf(p + "face." + kFace[i].key, 0.f)));
        for (int i = 0; i < NFIT; ++i) s.fit[i] = std::min(kFitHi, std::max(kFit[i].lo, ini.getf(p + "fit." + kFit[i].key, 0.f)));
        for (int i = 0; i < 4; ++i) s.bounce[i] = std::min(kBounce[i].hi, std::max(0.f, ini.getf(p + "bounce." + kBounce[i].key, kBounce[i].def)));
        s.stand = ini.geti(p + "stand", 1) != 0;
        const float own = ini.getf(p + "own_size", 0.f);
        s.own = std::isfinite(own) && own > 0.8f && own < 1.25f ? own : 0.f;
        const std::string bp = p + "base.";
        for (const auto& kv : ini.kv) {
            if (kv.first.compare(0, bp.size(), bp) != 0) continue;
            const uint32_t id = uint32_t(strtoul(kv.first.c_str() + bp.size(), nullptr, 16));
            const float v = strtof(kv.second.c_str(), nullptr);
            if (id && std::isfinite(v) && s.base.size() < 4096) s.base[id] = std::min(kCtlMax, std::max(kCtlMin, v));
        }
    }
}

void save() {
    util::Ini ini;
    auto num = [](float v) { char b[32]; snprintf(b, sizeof b, "%g", double(v)); return std::string(b); };
    for (int w = 0; w < 2; ++w) {
        const Shape& s = g_s[w];
        const std::string p = std::string(whoKey(w)) + ".";
        for (int i = 0; i < NC; ++i) if (s.body[i] != 0) ini.set(p + "body." + kControls[i].key, num(s.body[i]));
        if (s.size != 100.f) ini.set(p + "size", num(s.size));
        for (int i = 0; i < NF; ++i) if (s.face[i] != 0) ini.set(p + "face." + kFace[i].key, num(s.face[i]));
        for (int i = 0; i < NFIT; ++i) if (s.fit[i] != 0) ini.set(p + "fit." + kFit[i].key, num(s.fit[i]));
        for (int i = 0; i < 4; ++i) if (s.bounce[i] != kBounce[i].def) ini.set(p + "bounce." + kBounce[i].key, num(s.bounce[i]));
        if (!s.stand) ini.seti(p + "stand", 0);
        if (s.own > 0) ini.set(p + "own_size", num(s.own));
        for (const auto& b : s.base) { char k[16]; snprintf(k, sizeof k, "%08X", b.first); ini.set(p + "base." + k, num(b.second)); }
    }
    if (!ini.save(iniPath(), "# BodyKit Body Shape: what you set for Jason and Lucia.\n"
                             "# base.* are the character's own body values, read before anything was changed: delete this file to start over.\n"))
        util::log("bodyshape: could not write bodyshape.ini");
}
void touch() { g_dirtySave = true; g_saveAt = util::now() + 1.0; }

bool anyBody(const Shape& s) { for (float v : s.body) if (v != 0) return true; return false; }
bool anyFace(const Shape& s) { for (float v : s.face) if (v != 0) return true; return false; }
bool anyFit(const Shape& s) { for (float v : s.fit) if (v != 0) return true; return false; }
bool anyBounce(const Shape& s) { return s.bounce[0] > 0 || s.bounce[1] > 0; }
bool anyActive(const Shape& s) { return anyBody(s) || s.size > 100.f || anyFace(s) || anyFit(s) || anyBounce(s); }
float faceValue(int i, float pct) { return pct >= 0 ? pct / 100.f * kFace[i].hi : -pct / 100.f * kFace[i].lo; }

// ============================================================================================
//  Live Gain (fork addition): the body grows from the character's own toward a saved full-weight shape.
//  0% is the character's own body, 100% is the full-weight shape (livegain.ini). Each meal raises the goal;
//  the body eases toward it over the settle time, so it fills out live instead of jumping.
//  It drives the same sliders as Body Shape, so everything Body Shape does to keep the body applies.
// ============================================================================================
// Gain order (build 7): each control belongs to a body region, and each region grows over its own window of the overall
// weight (start..end percent). At 100% every region is at the full-weight shape, so the target is unchanged; below it,
// early regions are ahead and late ones behind. Losing runs the same windows backwards: last on, first off.
enum Region { R_BELLY, R_WAIST, R_HIPS, R_BUTT, R_THIGHS, R_CHEST, R_BACK, R_ARMS, R_SHOULDERS, R_CALVES, R_NECK, R_FACE, R_COUNT };
const char* const kRegionKey[R_COUNT] = {"belly", "waist", "hips", "butt", "thighs", "chest", "back", "arms", "shoulders", "calves", "neck", "face"};
const char* const kRegionName[R_COUNT] = {"Belly", "Waist & Love Handles", "Hips", "Butt", "Thighs", "Chest & Breasts", "Back",
                                          "Arms", "Shoulders", "Calves", "Neck", "Face"};
struct OrderPreset { const char* key; const char* name; float win[R_COUNT][2]; };
//                         belly     waist     hips      butt      thighs    chest     back      arms      shoulders calves    neck      face
const OrderPreset kOrder[] = {
    {"even", "Even", {{0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}, {0, 100}}},
    {"balanced", "Balanced", {{0, 70}, {10, 80}, {0, 75}, {5, 75}, {5, 80}, {10, 85}, {20, 90}, {20, 90}, {35, 95}, {35, 95}, {45, 100}, {50, 100}}},
    {"apple", "Apple (belly first)", {{0, 60}, {5, 70}, {30, 95}, {35, 95}, {40, 100}, {15, 80}, {10, 75}, {30, 90}, {35, 90}, {50, 100}, {25, 85}, {30, 90}}},
    {"pear", "Pear (hips first)", {{20, 85}, {15, 80}, {0, 60}, {0, 60}, {5, 70}, {40, 95}, {35, 90}, {30, 90}, {45, 100}, {25, 85}, {50, 100}, {55, 100}}},
    {"hourglass", "Hourglass (bust and hips first)", {{20, 90}, {25, 95}, {0, 70}, {0, 75}, {5, 80}, {0, 70}, {25, 90}, {20, 90}, {30, 95}, {30, 95}, {45, 100}, {50, 100}}},
};
constexpr int kOrderPresets = int(sizeof kOrder / sizeof kOrder[0]);
constexpr int kOrderCustom = kOrderPresets;   // the list's last entry
bool startsWith(const char* s, const char* p) { return strncmp(s, p, strlen(p)) == 0; }
int bodyRegion(int i) {
    const char* k = kControls[i].key;
    if (startsWith(k, "chest_") || startsWith(k, "breast_") || startsWith(k, "cleavage")) return R_CHEST;
    if (startsWith(k, "belly_")) return R_BELLY;
    if (startsWith(k, "love_handles")) return R_WAIST;
    if (startsWith(k, "hip_")) return R_HIPS;
    if (startsWith(k, "butt_")) return R_BUTT;
    if (startsWith(k, "thigh_")) return R_THIGHS;
    if (startsWith(k, "calf_")) return R_CALVES;
    if (startsWith(k, "shoulder_")) return R_SHOULDERS;
    if (startsWith(k, "back_")) return R_BACK;
    if (startsWith(k, "neck_")) return R_NECK;
    return R_ARMS;  // upper arm, biceps, triceps, forearm
}
int faceRegion(int i) { return kFace[i].section == S_NECK ? R_NECK : R_FACE; }
int fitRegion(int i) {
    static const int r[] = {R_CHEST, R_BELLY, R_HIPS, R_THIGHS, R_SHOULDERS, R_CHEST, R_SHOULDERS, R_ARMS};
    return i < int(sizeof r / sizeof r[0]) ? r[i] : R_BELLY;
}

struct LiveGain {
    bool on = false;
    float meal = 5.f;                // percent per meal
    float settle = 60.f;             // seconds for one meal to show in full
    float prog[2] = {};              // percent shown now
    float goal[2] = {};              // percent it's growing toward
    float shown[2] = {-1.f, -1.f};   // percent last written into the sliders (-1: not yet)
    Shape target[2];                 // the full-weight shape
    // 1.0.0: keyframes, shapes at points between 0% (the character's own) and 100% (the full weight); up to 4 each
    struct Key { float at; Shape s; };
    std::vector<Key> keys[2];
    int pace = 1;                    // 0 Slow, 1 Normal, 2 Fast, 3 Custom
    bool setupDone = false;          // the first-run questions were answered
    int version = 0;                 // the settings file's version (1: 1.0.0)
    bool hasTarget[2] = {};
    bool loaded = false, dirty = false;
    double saveAt = 0, last = 0;
    int trigSlot = -1;               // attribute slot that rises when the character eats (-1: meals by hand only)
    float perPoint = 5.f;            // percent added for each point that slot rises
    // Calorie trigger: the day's calorie intake, a float in steps of 100/12 at a fixed address (Vodka lays out the
    // game's script memory the same way every launch). Trusted only while it holds a clean multiple of 100/12.
    bool calOn = true;
    uint64_t calAddr = 0x284346B48ull;
    float perCal = 0.25f;            // percent weight per calorie point (100 points: a full day's need)
    bool calValid = false;
    float calLast = -1.f, calNow = -1.f;
    double calSeenAt = 0, calPollAt = 0;
    // Rules (build 5): calories count toward gain only above gainStart; a day that ends asleep below lossBelow loses weight.
    float gainStart = 125.f;         // calories: only what's eaten above this grows the body (125: only past the game's cap)
    bool lossOn = true;
    float lossPct = 5.f;             // percent weight lost for a lean day
    bool lossSame = true;            // the loss is Gain Per Meal
    bool lossScale = false;          // scale the loss by how far below lossBelow the day ended
    float lossBelow = 100.f;         // calories: a day that ends below this, asleep, loses weight
    // Meal counter past the cap (found later): any rise of this value is one meal (0: none yet; type 0 float, 1 int32)
    uint64_t mealAddr = 0;
    int mealType = 0;
    bool mealOn = false;             // the memory meal counter above (off: 284346B6C turned out to be a timer)
    bool itemMeals = false;          // each food item she starts eating (an item interaction) is one meal
    std::vector<uint32_t> foodItems; // item ids learned as food (Learn Food Item)
    std::vector<uint32_t> foodStates;// interaction states learned as food (the game reports no item id while eating)
    int foodMode = 0;                // 0: Any Food (every item she takes bites of), 1: Learned Only
    std::vector<uint32_t> notFood;   // item ids marked Not Food (never meals, in either mode)
    float mealLast = 0.f;
    bool mealHave = false;
    // Gain order (build 7), per character
    int order[2] = {2, 1};                  // Jason apple, Lucia balanced
    bool charOn[2] = {true, true};          // which characters gain (Who Gains)
    // 0.3.0: the pause menu's WEIGHT line follows the weight, from the game's own number to Full Weight
    bool pauseOn = true;
    bool hold = false;
    bool copies = true;                     // 1.0.0: the companion's, the wardrobe's and the pause menu's copies are shaped too                      // 1.0.0: Hold Weight: no gain or loss from eating or sleeping
    float fullLb[2] = {400.f, 350.f};       // pounds at 100% (Jason, Lucia)
    float armsMax[2] = {10.f, 12.f};        // 1.0.0: degrees the arms hang out at full hips (Arms Clear Hips), 0: off                  // kOrder index, or kOrderCustom
    float win[2][R_COUNT][2] = {};          // each region's window, percent of the overall weight
    // Fullness (build 7): a meal swells the belly for a while on top of the weight; it settles over game time
    bool fullOn = true;
    float fullPerMeal = 25.f;               // percent fullness a meal adds (scaled down when she was hungry)
    float fullHours = 3.f;                  // game hours for 100% fullness to settle
    float fullFood = 120.f;                 // 1.0.0: calories of bites that fill an empty belly (Heavy Weight's 120)
    float fullSlim = 25.f;                  // how much of the fullness shape shows on her own body (percent); it grows
                                            // with the belly region to all of it once the belly is full
    float full[2] = {};                     // fullness she's heading to
    float fullNow[2] = {};                  // fullness shown
    float fullShown[2] = {-1.f, -1.f};
    float fullBody[2][NC] = {};             // the fullness shape: added to the sliders at 100% fullness
};
constexpr float kCalUnit = 100.f / 12.f;
LiveGain g_lg;
bool g_lgWatch = false;              // log every attribute rank change (diagnostics)
constexpr int kLgSlots = 36;         // attribute slots 0..35 (the ranks Kerosene already reads go up to 35)
int g_lgRank[kLgSlots] = {};
int g_lgRankWho = -1;
double g_lgPollAt = 0;
float g_lgTrigUi = -1.f;
float g_lgPerDayUi = 25.f;
// Game clock: sleeping fast-forwards it; a day reset soon after enough fast-forward is a night slept.
int g_lgClockPrev = -1;              // game minutes (day of month * 1440 + minute of day) at the last poll
double g_lgClockAt = 0, g_lgFastAt = 0;
float g_lgFastMin = 0.f;             // game minutes fast-forwarded in the current burst
float g_lgCalAtSleep = 0.f;          // the day's calories when the burst began (the day she slept on)
float g_lgSleepCal[2] = {};          // 1.0.0: each character's, from their record
bool g_lgSleepKnown[2] = {};
bool g_lgCalAtSleepKnown = false;
bool g_lgSleepDone = true;           // this burst's day-end was handled
// Neighbourhood watch: the dwords around the calorie value, logged when they change (to find a meal counter)
constexpr int kLgNb = 96;            // dwords from calAddr - 0xC0
uint32_t g_lgNb[kLgNb] = {};
int g_lgNbChanges[kLgNb] = {};
bool g_lgNbHave = false;
double g_lgNbAt = 0;
float g_lgMealPending = 0.f;       // meals stamped below Gain Starts At, waiting for their calories
// Item interactions (eating a handheld item): the player's, read five times a second
bool g_lgItRun = false, g_lgItCounted = false, g_lgItBad = false;
uint32_t g_lgItId = 0, g_lgItState = 0, g_lgItLast = 0;
std::vector<uint32_t> g_lgItStates, g_lgItLastStates;  // states seen in the current interaction, and the last finished one
bool g_lgItFood = false;            // this interaction's item was a learned food item
bool g_lgItAnyId = false;           // the game gave an item id during this interaction
uint32_t g_lgItFoodId = 0;
uint32_t g_lgItCurId = 0;           // this interaction's item id (0: the game gave none)
uint32_t g_lgItDoneId = 0;          // the last finished interaction's item id, for Not Food: Last Item
// The last meal counted from eating, so Not Food: Last Item can take it back
struct { int who = -1; uint32_t id = 0; double at = -1000; float goal = 0, pend = 0, full = 0; } g_lgLastMeal;
double g_lgItStart = 0;             // when this interaction began
// Picking food up and holding it (seen at the start of every eating interaction, 1.0.2.1): not bites.
constexpr uint32_t kHoldStates[] = {0x0C411A1Eu, 0x5B8BFBB2u};
constexpr int kMinBiteStates = 2;   // other states an interaction must go through to count as eaten (a put-down has fewer)
double g_lgItAt = 0, g_lgItLastAt = -100;
double g_lgMealUntil = 0;
int g_lgMenu = -1;
int g_lgOrderMenu = -1, g_lgRegionMenu = -1, g_lgFullMenu = -1, g_lgGrowthMenu = -1, g_lgLossMenu = -1;
int g_lgMealsMenu = -1, g_lgTargetMenu = -1, g_lgDiagMenu = -1;
int g_shapeMenu = -1, g_slotMenu = -1, g_resetMenu = -1;
int g_lgTestMenu = -1, g_lgKeyMenu = -1, g_lgHistMenu = -1, g_lgProfMenu = -1;
bool g_lgDev = false;  // livegain.ini dev=1: the Diagnostics page and the older triggers
float g_lgGoalUi = 0.f;

std::wstring lgPath() { return util::dataDir() + L"livegain.ini"; }
float lgClamp(float v, float lo, float hi) { return std::isfinite(v) ? std::min(hi, std::max(lo, v)) : lo; }

void lgReadShape(const util::Ini& ini, const std::string& p, Shape& s) {
    for (int i = 0; i < NC; ++i) s.body[i] = lgClamp(ini.getf(p + "body." + kControls[i].key, 0.f), -100.f, 150.f);
    s.size = lgClamp(ini.getf(p + "size", 100.f), 100.f, 200.f);
    for (int i = 0; i < NF; ++i) s.face[i] = lgClamp(ini.getf(p + "face." + kFace[i].key, 0.f), -100.f, 100.f);
    for (int i = 0; i < NFIT; ++i) s.fit[i] = lgClamp(ini.getf(p + "fit." + kFit[i].key, 0.f), kFit[i].lo, kFitHi);
    for (int i = 0; i < 4; ++i) s.bounce[i] = lgClamp(ini.getf(p + "bounce." + kBounce[i].key, kBounce[i].def), 0.f, kBounce[i].hi);
}

void lgWriteShape(util::Ini& ini, const std::string& p, const Shape& t) {
    auto num = [](float v) { char b[32]; snprintf(b, sizeof b, "%g", double(v)); return std::string(b); };
    for (int i = 0; i < NC; ++i) if (t.body[i] != 0) ini.set(p + "body." + kControls[i].key, num(t.body[i]));
    if (t.size != 100.f) ini.set(p + "size", num(t.size));
    for (int i = 0; i < NF; ++i) if (t.face[i] != 0) ini.set(p + "face." + kFace[i].key, num(t.face[i]));
    for (int i = 0; i < NFIT; ++i) if (t.fit[i] != 0) ini.set(p + "fit." + kFit[i].key, num(t.fit[i]));
    for (int i = 0; i < 4; ++i) if (t.bounce[i] != kBounce[i].def) ini.set(p + "bounce." + kBounce[i].key, num(t.bounce[i]));
}

// Built-in full-weight templates, used when livegain.ini has no shape for a character (a fresh install). Lucia's was
// tuned in game; Jason's is a belly-led starting point: adjust it and Set Full Weight From Current Sliders.
const char* const kDefLucia[] = {"body.chest_fat=150", "body.chest_muscle=-50", "body.breast_size=40", "body.breast_height=-20", "body.breast_spacing=-25", "body.breast_round=-25", "body.chest_height=-100", "body.belly_fat=150", "body.belly_muscle=-50", "body.belly_round=50", "body.love_handles=150", "body.love_handles_muscle=-50", "body.hip_fat=150", "body.hip_muscle=-50", "body.hip_width=-50", "body.hip_height=-100", "body.butt_fat=150", "body.butt_muscle=-50", "body.butt_size=65", "body.thigh_fat=150", "body.thigh_muscle=-50", "body.calf_fat=150", "body.calf_muscle=-50", "body.shoulder_fat=150", "body.shoulder_muscle=-50", "body.upper_arm_fat=150", "body.upper_arm_muscle=-50", "body.triceps=-50", "body.forearm_fat=135", "body.forearm_muscle=-50", "body.back_fat=150", "body.back_muscle=-50", "body.neck_fat=150", "body.neck_muscle=-50", "face.jaw_w=100", "face.chin_s=100", "face.cheek_s=100", "face.cheek_o=100", "fit.shoulder_w=7", "bounce.breast=200", "bounce.butt=200"};
const char* const kDefJason[] = {"body.chest_fat=130", "body.chest_muscle=-40", "body.breast_size=25", "body.belly_fat=150", "body.belly_muscle=-50", "body.belly_round=80", "body.love_handles=150", "body.love_handles_muscle=-50", "body.hip_fat=90", "body.hip_muscle=-30", "body.butt_fat=80", "body.butt_muscle=-30", "body.thigh_fat=110", "body.thigh_muscle=-30", "body.calf_fat=80", "body.calf_muscle=-30", "body.shoulder_fat=120", "body.shoulder_muscle=-30", "body.upper_arm_fat=130", "body.upper_arm_muscle=-40", "body.forearm_fat=100", "body.forearm_muscle=-30", "body.back_fat=150", "body.back_muscle=-40", "body.neck_fat=150", "body.neck_muscle=-40", "face.jaw_w=100", "face.chin_s=100", "face.cheek_s=100", "face.cheek_o=80", "fit.shoulder_w=5"};
void lgDefaultShape(int w, Shape& t) {
    util::Ini d;
    const auto put = [&d](const char* kv) {
        const char* eq = strchr(kv, '=');
        if (eq) d.set(std::string(kv, size_t(eq - kv)), std::string(eq + 1));
    };
    if (w == 1) for (const char* kv : kDefLucia) put(kv);
    else for (const char* kv : kDefJason) put(kv);
    lgReadShape(d, "", t);
}
bool lgActive(int who) { return g_lg.on && who >= 0 && who < 2 && g_lg.charOn[who] && g_lg.hasTarget[who]; }

void lgLoad() {
    if (g_lg.loaded) return;
    g_lg.loaded = true;
    util::Ini ini;
    if (!ini.load(lgPath())) { util::log("livegain: no livegain.ini yet (Live Gain > Set Full Weight From Current Sliders makes one)"); return; }
    g_lg.on = ini.geti("on", 1) != 0;
    g_lg.meal = lgClamp(ini.getf("meal_percent", 5.f), 0.5f, 50.f);
    g_lg.settle = lgClamp(ini.getf("settle_seconds", 5.f), 5.f, 1800.f);
    g_lg.trigSlot = std::min(kLgSlots - 1, std::max(-1, ini.geti("trigger_slot", -1)));
    g_lg.perPoint = lgClamp(ini.getf("gain_per_point", 5.f), 0.1f, 50.f);
    g_lg.calOn = ini.geti("calorie_trigger", 1) != 0;
    {
        const std::string a = ini.get("calorie_addr", "284346B48");
        const uint64_t v = strtoull(a.c_str(), nullptr, 16);
        g_lg.calAddr = v >= 0x10000ull && v < 0x7FFFFFFF0000ull ? v : 0;
    }
    g_lg.perCal = lgClamp(ini.getf("gain_per_calorie", 2.f), 0.01f, 5.f);
    g_lg.gainStart = lgClamp(ini.getf("gain_starts_at", 125.f), 0.f, 125.f);
    g_lg.lossOn = ini.geti("loss_on", 1) != 0;
    g_lg.lossPct = lgClamp(ini.getf("loss_percent", 5.f), 0.f, 100.f);
    g_lg.lossSame = ini.geti("loss_same_as_gain", 1) != 0;
    g_lg.lossScale = ini.geti("loss_scale_by_shortfall", 0) != 0;
    g_lg.lossBelow = lgClamp(ini.getf("loss_below", 100.f), 0.f, 125.f);
    {
        const uint64_t v = strtoull(ini.get("meal_addr", "0").c_str(), nullptr, 16);
        g_lg.mealAddr = v >= 0x10000ull && v < 0x7FFFFFFF0000ull ? v : 0;
        g_lg.mealType = ini.geti("meal_type", 0) == 1 ? 1 : 0;
    }
    g_lg.mealOn = ini.geti("meal_on", 0) != 0;
    g_lg.itemMeals = ini.geti("item_meals", 1) != 0;
    g_lg.foodMode = ini.get("food_mode", "any") == "learned" ? 1 : 0;
    g_lg.fullOn = ini.geti("fullness_on", 1) != 0;
    g_lg.fullPerMeal = lgClamp(ini.getf("fullness_per_meal", 25.f), 0.f, 100.f);
    g_lg.fullHours = lgClamp(ini.getf("fullness_hours", 3.f), 0.5f, 24.f);
    g_lg.fullSlim = lgClamp(ini.getf("fullness_when_slim", 25.f), 0.f, 100.f);
    g_lg.fullFood = lgClamp(ini.getf("fullness_full_at", 120.f), 20.f, 600.f);
    g_lg.pauseOn = ini.geti("pause_weight", 1) != 0;
    g_lg.hold = ini.geti("hold_weight", 0) != 0;
    g_lg.version = ini.geti("settings_version", 0);
    g_lgDev = ini.geti("dev", 0) != 0;
    g_lg.setupDone = ini.geti("setup_done", 0) != 0;
    g_lg.pace = std::min(3, std::max(0, ini.geti("pace", 1)));
    if (g_lg.version < 1) {  // from before 1.0.0: bites now count past the cap, so the old per-calorie rates would be far too fast
        g_lg.pace = 1;
        g_lg.perCal = 0.2f;
        g_lg.meal = 5.f;
        g_lg.version = 1;
        g_lg.dirty = true;
        g_lg.saveAt = util::now() + 1.0;
        util::log("livegain: settings from before 1.0.0: gain set to the Normal pace (bites past the cap count now)");
    }
    g_lg.copies = ini.geti("shape_copies", 1) != 0;
    g_lg.foodItems.clear();
    g_lg.foodStates.clear();
    {
        const std::string list = ini.get("food_states", "");
        size_t a = 0;
        while (a < list.size()) {
            size_t b = list.find(',', a);
            if (b == std::string::npos) b = list.size();
            const uint32_t id = uint32_t(strtoul(list.substr(a, b - a).c_str(), nullptr, 16));
            if (id && g_lg.foodStates.size() < 64) g_lg.foodStates.push_back(id);
            a = b + 1;
        }
    }
    g_lg.notFood.clear();
    {
        const std::string list = ini.get("not_food", "");
        size_t a = 0;
        while (a < list.size()) {
            size_t b = list.find(',', a);
            if (b == std::string::npos) b = list.size();
            const uint32_t id = uint32_t(strtoul(list.substr(a, b - a).c_str(), nullptr, 16));
            if (id && g_lg.notFood.size() < 64) g_lg.notFood.push_back(id);
            a = b + 1;
        }
    }
    {
        const std::string list = ini.get("food_items", "");
        size_t a = 0;
        while (a < list.size()) {
            size_t b = list.find(',', a);
            if (b == std::string::npos) b = list.size();
            const uint32_t id = uint32_t(strtoul(list.substr(a, b - a).c_str(), nullptr, 16));
            if (id && g_lg.foodItems.size() < 64) g_lg.foodItems.push_back(id);
            a = b + 1;
        }
    }
    for (int w = 0; w < 2; ++w) {
        const std::string p = std::string(whoKey(w)) + ".";
        g_lg.prog[w] = g_lg.goal[w] = lgClamp(ini.getf(p + "progress", 0.f), 0.f, 100.f);
        lgReadShape(ini, p, g_lg.target[w]);
        g_lg.hasTarget[w] = anyActive(g_lg.target[w]);
        if (!g_lg.hasTarget[w]) {  // a fresh install: the built-in template
            lgDefaultShape(w, g_lg.target[w]);
            g_lg.hasTarget[w] = anyActive(g_lg.target[w]);
            util::log("livegain: %s has no full weight in livegain.ini: using the built-in template", whoName(w));
        }
        g_lg.charOn[w] = ini.geti(p + "gain", 1) != 0;
        g_lg.fullLb[w] = lgClamp(ini.getf(p + "full_lb", w == 1 ? 350.f : 400.f), 100.f, 900.f);
        g_lg.armsMax[w] = lgClamp(ini.getf(p + "arms_out", w == 1 ? 12.f : 10.f), 0.f, 30.f);
        g_lg.keys[w].clear();
        {   // keyframes: "<who>.keys=30,60", each "<who>.key30." a shape
            const std::string list = ini.get(p + "keys", "");
            size_t a = 0;
            while (a < list.size() && g_lg.keys[w].size() < 4) {
                size_t b = list.find(',', a);
                if (b == std::string::npos) b = list.size();
                const float at = float(atof(list.substr(a, b - a).c_str()));
                if (at >= 5.f && at <= 95.f) {
                    LiveGain::Key k{at, Shape{}};
                    lgReadShape(ini, p + util::fmt("key%.0f.", double(at)), k.s);
                    g_lg.keys[w].push_back(k);
                }
                a = b + 1;
            }
            std::sort(g_lg.keys[w].begin(), g_lg.keys[w].end(), [](const LiveGain::Key& x, const LiveGain::Key& y) { return x.at < y.at; });
        }
        {   // gain order: a preset by name, or custom windows
            const std::string o = ini.get(p + "order", w == 1 ? "balanced" : "apple");
            g_lg.order[w] = kOrderCustom;
            for (int k = 0; k < kOrderPresets; ++k) if (o == kOrder[k].key) g_lg.order[w] = k;
            const int base = g_lg.order[w] == kOrderCustom ? 1 : g_lg.order[w];
            for (int r = 0; r < R_COUNT; ++r) {
                float a = kOrder[base].win[r][0], b = kOrder[base].win[r][1];
                if (g_lg.order[w] == kOrderCustom) {
                    const std::string v = ini.get(p + "order." + kRegionKey[r], "");
                    float x = 0, y = 0;
                    if (sscanf(v.c_str(), "%f,%f", &x, &y) == 2) { a = x; b = y; }
                }
                a = lgClamp(a, 0.f, 95.f);
                b = lgClamp(b, a + 5.f, 100.f);
                g_lg.win[w][r][0] = a, g_lg.win[w][r][1] = b;
            }
        }
        for (int i = 0; i < NC; ++i) {
            const float def = !strcmp(kControls[i].key, "belly_round") ? 100.f : !strcmp(kControls[i].key, "belly_fat") ? 40.f : 0.f;
            g_lg.fullBody[w][i] = lgClamp(ini.getf(p + "full." + kControls[i].key, def), -100.f, 150.f);
        }
    }
    util::log("livegain: loaded (%s), Lucia %.0f%% %s, Jason %.0f%% %s, %.1f%% a meal over %.0f s", g_lg.on ? "on" : "off",
              double(g_lg.goal[1]), g_lg.hasTarget[1] ? "(target set)" : "(no target)", double(g_lg.goal[0]),
              g_lg.hasTarget[0] ? "(target set)" : "(no target)", double(g_lg.meal), double(g_lg.settle));
}

void lgSave() {
    util::Ini ini;
    auto num = [](float v) { char b[32]; snprintf(b, sizeof b, "%g", double(v)); return std::string(b); };
    ini.seti("on", g_lg.on ? 1 : 0);
    ini.set("meal_percent", num(g_lg.meal));
    ini.set("settle_seconds", num(g_lg.settle));
    ini.seti("trigger_slot", g_lg.trigSlot);
    ini.set("gain_per_point", num(g_lg.perPoint));
    ini.seti("calorie_trigger", g_lg.calOn ? 1 : 0);
    { char a[32]; snprintf(a, sizeof a, "%llX", (unsigned long long)g_lg.calAddr); ini.set("calorie_addr", a); }
    ini.set("gain_per_calorie", num(g_lg.perCal));
    ini.set("gain_starts_at", num(g_lg.gainStart));
    ini.seti("loss_on", g_lg.lossOn ? 1 : 0);
    ini.set("loss_percent", num(g_lg.lossPct));
    ini.seti("loss_same_as_gain", g_lg.lossSame ? 1 : 0);
    ini.seti("loss_scale_by_shortfall", g_lg.lossScale ? 1 : 0);
    ini.set("loss_below", num(g_lg.lossBelow));
    { char a[32]; snprintf(a, sizeof a, "%llX", (unsigned long long)g_lg.mealAddr); ini.set("meal_addr", a); }
    ini.seti("meal_type", g_lg.mealType);
    ini.seti("meal_on", g_lg.mealOn ? 1 : 0);
    ini.seti("item_meals", g_lg.itemMeals ? 1 : 0);
    ini.seti("fullness_on", g_lg.fullOn ? 1 : 0);
    ini.set("fullness_per_meal", num(g_lg.fullPerMeal));
    ini.set("fullness_hours", num(g_lg.fullHours));
    ini.set("fullness_when_slim", num(g_lg.fullSlim));
    ini.set("fullness_full_at", num(g_lg.fullFood));
    ini.seti("pause_weight", g_lg.pauseOn ? 1 : 0);
    ini.seti("hold_weight", g_lg.hold ? 1 : 0);
    ini.seti("settings_version", g_lg.version);
    ini.seti("setup_done", g_lg.setupDone ? 1 : 0);
    ini.seti("pace", g_lg.pace);
    ini.seti("shape_copies", g_lg.copies ? 1 : 0);
    {
        std::string list;
        for (uint32_t id : g_lg.foodItems) list += (list.empty() ? "" : ",") + util::fmt("%08X", id);
        ini.set("food_items", list);
        std::string sl;
        for (uint32_t st : g_lg.foodStates) sl += (sl.empty() ? "" : ",") + util::fmt("%08X", st);
        ini.set("food_states", sl);
        std::string nf;
        for (uint32_t id : g_lg.notFood) nf += (nf.empty() ? "" : ",") + util::fmt("%08X", id);
        ini.set("not_food", nf);
        ini.set("food_mode", g_lg.foodMode == 1 ? "learned" : "any");
    }
    for (int w = 0; w < 2; ++w) {
        const std::string p = std::string(whoKey(w)) + ".";
        ini.set(p + "progress", num(g_lg.goal[w]));  // the goal: a meal still settling isn't lost
        ini.seti(p + "gain", g_lg.charOn[w] ? 1 : 0);
        ini.set(p + "full_lb", num(g_lg.fullLb[w]));
        ini.set(p + "arms_out", num(g_lg.armsMax[w]));
        {
            std::string list;
            for (const auto& k : g_lg.keys[w]) {
                list += (list.empty() ? "" : ",") + util::fmt("%.0f", double(k.at));
                lgWriteShape(ini, p + util::fmt("key%.0f.", double(k.at)), k.s);
            }
            ini.set(p + "keys", list);
        }
        ini.set(p + "order", g_lg.order[w] == kOrderCustom ? "custom" : kOrder[g_lg.order[w]].key);
        for (int r = 0; r < R_COUNT; ++r)
            ini.set(p + "order." + kRegionKey[r], num(g_lg.win[w][r][0]) + "," + num(g_lg.win[w][r][1]));
        for (int i = 0; i < NC; ++i)
            if (g_lg.fullBody[w][i] != 0 || !strcmp(kControls[i].key, "belly_round") || !strcmp(kControls[i].key, "belly_fat"))
                ini.set(p + "full." + kControls[i].key, num(g_lg.fullBody[w][i]));
        if (!g_lg.hasTarget[w]) continue;
        const Shape& t = g_lg.target[w];
        for (int i = 0; i < NC; ++i) if (t.body[i] != 0) ini.set(p + "body." + kControls[i].key, num(t.body[i]));
        if (t.size != 100.f) ini.set(p + "size", num(t.size));
        for (int i = 0; i < NF; ++i) if (t.face[i] != 0) ini.set(p + "face." + kFace[i].key, num(t.face[i]));
        for (int i = 0; i < NFIT; ++i) if (t.fit[i] != 0) ini.set(p + "fit." + kFit[i].key, num(t.fit[i]));
        for (int i = 0; i < 4; ++i) if (t.bounce[i] != kBounce[i].def) ini.set(p + "bounce." + kBounce[i].key, num(t.bounce[i]));
    }
    if (!ini.save(lgPath(), "# BodyKit Live Gain: progress 0 = the character's own body, 100 = the full-weight shape below.\n"
                            "# The shape lines use Body Shape's slider values. Safe to edit while the game is closed.\n"))
        util::log("livegain: could not write livegain.ini");
}
void lgTouch() { g_lg.dirty = true; g_lg.saveAt = util::now() + 2.0; }

bool lgCalLive(double now);
// How far a region is along at an overall weight: 0 before its window, 1 after it, linear inside (its own growth rate).
float lgRegionFrac(int who, int r, float pct) {
    const float a = g_lg.win[who][r][0], b = g_lg.win[who][r][1];
    if (b <= a) return pct >= b ? 1.f : 0.f;
    return std::min(1.f, std::max(0.f, (pct - a) / (b - a)));
}
// The sliders for a weight (bounce strength scales, its softness and settling don't), plus fullness on the belly.
// The value at a region's own progress rp (0..100) through the keyframes: 0 at 0%, the full weight at 100%.
template <class F> float lgKeyed(int who, float rp, F get) {
    const auto& ks = g_lg.keys[who];
    float a0 = 0.f, v0 = 0.f;
    for (const auto& k : ks) {
        if (rp <= k.at) {
            const float t = k.at > a0 ? (rp - a0) / (k.at - a0) : 1.f;
            return v0 + (get(k.s) - v0) * t;
        }
        a0 = k.at, v0 = get(k.s);
    }
    const float t = a0 < 100.f ? (rp - a0) / (100.f - a0) : 1.f;
    return v0 + (get(g_lg.target[who]) - v0) * t;
}
void lgCompose(Shape& sh, int who, float pct, float full) {
    const Shape& t = g_lg.target[who];
    // Fullness in proportion to her size: a slim belly swells a little, a full-weight one all the way
    const float belly = lgRegionFrac(who, R_BELLY, pct);
    const float f = pct / 100.f, fu = full / 100.f * (g_lg.fullSlim + (100.f - g_lg.fullSlim) * belly) / 100.f;
    if (g_lg.keys[who].empty()) {
        for (int i = 0; i < NC; ++i)
            sh.body[i] = std::min(150.f, std::max(-100.f, t.body[i] * lgRegionFrac(who, bodyRegion(i), pct) + g_lg.fullBody[who][i] * fu));
        sh.size = 100.f + (t.size - 100.f) * f;
        for (int i = 0; i < NF; ++i) sh.face[i] = t.face[i] * lgRegionFrac(who, faceRegion(i), pct);
        for (int i = 0; i < NFIT; ++i) sh.fit[i] = t.fit[i] * lgRegionFrac(who, fitRegion(i), pct);
        sh.bounce[0] = t.bounce[0] * lgRegionFrac(who, R_CHEST, pct);
        sh.bounce[1] = t.bounce[1] * lgRegionFrac(who, R_BUTT, pct);
    } else {  // through the keyframes, each region at its own progress
        for (int i = 0; i < NC; ++i) {
            const float rp = 100.f * lgRegionFrac(who, bodyRegion(i), pct);
            sh.body[i] = std::min(150.f, std::max(-100.f, lgKeyed(who, rp, [i](const Shape& x) { return x.body[i]; }) + g_lg.fullBody[who][i] * fu));
        }
        sh.size = lgKeyed(who, pct, [](const Shape& x) { return x.size; });
        for (int i = 0; i < NF; ++i) sh.face[i] = lgKeyed(who, 100.f * lgRegionFrac(who, faceRegion(i), pct), [i](const Shape& x) { return x.face[i]; });
        for (int i = 0; i < NFIT; ++i) sh.fit[i] = lgKeyed(who, 100.f * lgRegionFrac(who, fitRegion(i), pct), [i](const Shape& x) { return x.fit[i]; });
        sh.bounce[0] = lgKeyed(who, 100.f * lgRegionFrac(who, R_CHEST, pct), [](const Shape& x) { return x.bounce[0]; });
        sh.bounce[1] = lgKeyed(who, 100.f * lgRegionFrac(who, R_BUTT, pct), [](const Shape& x) { return x.bounce[1]; });
    }
    sh.bounce[2] = t.bounce[2];
    sh.bounce[3] = t.bounce[3];
    sh.armsOut = g_lg.armsMax[who] * lgRegionFrac(who, R_HIPS, pct);
}
// A meal's fullness: less when she was hungry (under 25 calories: a quarter), all of it from 100 on.
void lgFullAdd(int who, float meals, double now) {
    if (!lgActive(who) || !g_lg.fullOn || g_lg.fullPerMeal <= 0.f || meals <= 0.f) return;
    float k = 1.f;
    if (lgCalLive(now)) k = std::min(1.f, std::max(0.25f, (g_lg.calNow - 25.f) / 75.f));
    const float was = g_lg.full[who];
    g_lg.full[who] = std::min(100.f, was + g_lg.fullPerMeal * meals * k);
    util::log("livegain: fullness %s %.0f%% -> %.0f%%", whoName(who), double(was), double(g_lg.full[who]));
}
// Fullness settles with game time (sleep empties it).
void lgFullSettle(int gameMinutes) {
    if (gameMinutes <= 0) return;
    const float d = float(gameMinutes) * 100.f / (g_lg.fullHours * 60.f);
    for (int w = 0; w < 2; ++w) g_lg.full[w] = std::max(0.f, g_lg.full[w] - d);
}

// 1.0.0: the character not played (the companion, a copy): its body follows its own weight too, without easing
void lgStepOther(int played) {
    if (played < 0) return;
    const int o = played == JASON ? LUCIA : JASON;
    if (!lgActive(o)) return;
    g_lg.prog[o] = g_lg.goal[o];
    g_lg.fullNow[o] = g_lg.fullOn ? g_lg.full[o] : 0.f;
    if (g_lg.shown[o] < 0 || std::fabs(g_lg.prog[o] - g_lg.shown[o]) >= 0.25f || std::fabs(g_lg.fullNow[o] - g_lg.fullShown[o]) >= 0.5f) {
        lgCompose(g_s[o], o, g_lg.prog[o], g_lg.fullNow[o]);
        g_lg.shown[o] = g_lg.prog[o];
        g_lg.fullShown[o] = g_lg.fullNow[o];
        touch();
    }
}
// Every frame while on: ease toward the goal, and write the sliders when the shown share moved a quarter percent.
// Body controls and size are recomputed by Body Shape every frame; face, fit and bounce rebind on each whole percent.
void lgStep(double now, int who) {
    if (g_lg.dirty && now >= g_lg.saveAt) { g_lg.dirty = false; lgSave(); }
    const double dt = g_lg.last > 0 ? std::min(1.0, std::max(0.0, now - g_lg.last)) : 0.0;
    g_lg.last = now;
    if (!lgActive(who)) return;
    float& p = g_lg.prog[who];
    const float goal = g_lg.goal[who];
    if (p != goal) {
        const float speed = std::max(g_lg.meal, 1.f) / std::max(g_lg.settle, 5.f);  // percent a second
        const float d = float(speed * dt);
        p = p < goal ? std::min(goal, p + d) : std::max(goal, p - d);
    }
    float& fn = g_lg.fullNow[who];
    const float fg = g_lg.fullOn ? g_lg.full[who] : 0.f;
    if (fn != fg) {
        const float d = float(std::max(g_lg.fullPerMeal, 5.f) / std::max(g_lg.settle, 5.f) * dt);  // a meal's fullness over the settle time
        fn = fn < fg ? std::min(fg, fn + d) : std::max(fg, fn - d);
    }
    const float was = g_lg.shown[who], fwas = g_lg.fullShown[who];
    if (was < 0 || std::fabs(p - was) >= 0.25f || (p == goal && p != was) || std::fabs(fn - fwas) >= 0.5f || (fn == fg && fn != fwas)) {
        lgCompose(g_s[who], who, p, fn);
        if (was < 0 || std::floor(p) != std::floor(was) || p == goal) g_faceDirty = g_fitDirty = g_bounceDirty = true;
        g_lg.shown[who] = p;
        g_lg.fullShown[who] = fn;
        touch();
    }
}

// The calorie value: read four times a second, guarded (a page that isn't there, or faults, is just "not found").
#if defined(_WIN32) && defined(_MSC_VER)
bool lgReadFloat(uintptr_t a, float* out) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
        return false;
    __try {
        *out = *reinterpret_cast<const volatile float*>(a);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
#else
bool lgReadFloat(uintptr_t, float*) { return false; }
#endif
bool lgCalLive(double now) { return g_lg.calOn && g_lg.calValid && now - g_lg.calSeenAt < 5.0; }
bool lgReadU32(uintptr_t a, uint32_t* out) {
    float f = 0;
    if (!lgReadFloat(a, &f)) return false;
    memcpy(out, &f, 4);
    return true;
}
void lgAdd(int who, float add, const char* why) {
    if (!lgActive(who) || add == 0.f) return;
    if (g_lg.hold) { util::log("livegain: %s: %s held (Hold Weight)", why, whoName(who)); return; }
    if (saves::loading()) return;
    const float was = g_lg.goal[who];
    g_lg.goal[who] = std::min(100.f, std::max(0.f, was + add));
    if (g_lg.goal[who] == was) return;
    lgTouch();
    util::log("livegain: %s: %s %+.1f%% (%.1f%% -> %.1f%%)", why, whoName(who), double(g_lg.goal[who] - was), double(was), double(g_lg.goal[who]));
    util::toast("Live Gain: %s %s to %.0f%%", whoName(who), add > 0 ? "growing" : "slimming", double(g_lg.goal[who]));
}
float lgMealGain() { return g_lg.meal; }
float lgLossAmount(float dayTotal) {
    float l = g_lg.lossSame ? g_lg.meal : g_lg.lossPct;
    if (g_lg.lossScale && g_lg.lossBelow > 0) l *= std::min(1.f, std::max(0.f, (g_lg.lossBelow - dayTotal) / g_lg.lossBelow));  // 0 or a deficit: all of it
    return l;
}

// The game clock, four times a second: a burst of fast-forward (sleeping) is summed; it ends after 20 s of normal time.
void lgHistoryAdd(int gameDay);
double g_lgWorldAt = -100.0;  // 1.0.0: when the world last came back (a load): the clock's jump then isn't sleep
void lgClock(double now) {
    const int gm = CLOCK::GET_CLOCK_DAY_OF_MONTH() * 1440 + CLOCK::GET_CLOCK_HOURS() * 60 + CLOCK::GET_CLOCK_MINUTES();
    if (saves::loading() || now - g_lgWorldAt < 15.0) {
        g_lgClockPrev = gm;
        g_lgClockAt = now;
        return;
    }
    {   // 1.0.0: a row of Weight History for each new game day
        static int lastDay = -1;
        const int day = CLOCK::GET_CLOCK_DAY_OF_MONTH();
        if (lastDay >= 0 && day != lastDay && (lgActive(0) || lgActive(1))) lgHistoryAdd(day);
        lastDay = day;
    }
    if (g_lgClockPrev >= 0 && g_lgClockAt > 0) {
        const double dt = std::max(0.05, now - g_lgClockAt);
        int d = gm - g_lgClockPrev;
        if (d < -1440 * 20) d = 0;   // a month boundary: don't guess
        if (d > 0 && d < 1440 * 3) lgFullSettle(d);
        if (d > 0 && (d / dt > 30.0 || d >= 120)) {  // fast-forward, or a jump of 2+ game hours at once
            if (now - g_lgFastAt > 20.0) {  // a new burst: the day she's sleeping on ends with these calories
                g_lgFastMin = 0.f;
                g_lgSleepDone = false;
                g_lgCalAtSleepKnown = g_lg.calValid && g_lg.calLast > -1000.f;
                g_lgCalAtSleep = g_lgCalAtSleepKnown ? g_lg.calLast : 0.f;
                for (int w = 0; w < 2; ++w) g_lgSleepKnown[w] = fitness::calories(w, &g_lgSleepCal[w]);
            }
            g_lgFastMin += float(d);
            g_lgFastAt = now;
        }
    }
    g_lgClockPrev = gm;
    g_lgClockAt = now;
}
bool lgSleptRecently(double now) { return g_lgFastMin >= 180.f && now - g_lgFastAt < 120.0; }

// The day's calories, four times a second. One clean multiple of 100/12 confirms the address; after that the value is
// followed as it counts up during a meal. Only what's eaten above Gain Starts At grows the body. A drop to (near) zero is
// the day's end: if she slept and the day ended below Loss Below, she loses weight.
void lgCal(double now, int who) {
    // 1.0.0: the played character's own fitness record when it's found (any layer, either character), else the address
    uintptr_t addr = fitness::caloriesAddr(who);
    if (!addr) addr = uintptr_t(g_lg.calAddr);
    static uintptr_t lastAddr = 0;
    if (addr != lastAddr) {
        if (lastAddr) util::log("livegain: the day's calories are read at %llX now (%s)", (unsigned long long)addr,
                                fitness::caloriesAddr(who) ? "the character's record" : "calorie_addr");
        lastAddr = addr;
        g_lg.calValid = false;
        g_lg.calLast = -1.f;
    }
    if (!g_lg.calOn || !addr) { g_lg.calValid = false; g_lg.calLast = -1.f; return; }
    if (now < g_lg.calPollAt) return;
    g_lg.calPollAt = now + 0.25;
    lgClock(now);
    // a sleep finished (3+ game hours fast-forwarded, then 10 s of normal time): the day she slept on is over
    if (!g_lgSleepDone && g_lgFastMin >= 180.f && now - g_lgFastAt > 10.0) {
        g_lgSleepDone = true;
        // 1.0.0: each character gaining, by their own day (the record's; the played one's address when no record is found)
        for (int w = 0; w < 2; ++w) {
            if (!lgActive(w)) continue;
            float raw = 0;
            if (g_lgSleepKnown[w]) raw = g_lgSleepCal[w];
            else if (w == who && g_lgCalAtSleepKnown) raw = g_lgCalAtSleep;
            else {
                util::log("livegain: %s slept, but the day's calories weren't known when the night began: no loss", whoName(w));
                continue;
            }
            // the game's calories move in steps of 100/12 and are stored inexactly (100 can be 99.99998): snap to the step
            const float day = std::round(raw / kCalUnit) * kCalUnit;
            util::log("livegain: %s slept after a day of %.2f calories (%.4f stored)", whoName(w), double(day), double(raw));
            if (g_lg.lossOn && day < g_lg.lossBelow - 0.01f) {
                char why[96];
                snprintf(why, sizeof why, "a lean day (%.1f calories) and a night's sleep", double(day));
                lgAdd(w, -lgLossAmount(day), why);
            }
        }
        g_lgMealPending = 0.f;
    }
    float v = 0;
    // the day's calories: a deficit (below 0) is real, the game keeps subtracting what she burns
    const bool sane = lgReadFloat(addr, &v) && std::isfinite(v) && v >= -1000.f && v <= 3000.f;
    const bool clean = sane && std::fabs(v / kCalUnit - std::round(v / kCalUnit)) < 0.02f;
    // Arm on a clean step, or on any plausible day value (a deficit drains smoothly between steps, so after a character
    // switch the value can sit off the step grid for a long time: build 8 no longer waits for a step)
    const bool plausible = sane && v >= -500.f && v <= 130.f;
    if (!g_lg.calValid) {
        if (!clean && !plausible) return;
        util::log("livegain: calorie value at %llX: %.2f%s", (unsigned long long)addr, double(v), clean ? "" : " (between steps)");
        g_lg.calValid = true;
        g_lg.calLast = v;
    }
    if (!sane) {
        util::log("livegain: the calorie value at %llX can't be read or is out of range: calorie trigger paused", (unsigned long long)addr);
        g_lg.calValid = false;
        g_lg.calLast = -1.f;
        return;
    }
    g_lg.calSeenAt = now;
    g_lg.calNow = v;
    static float pending = 0.f;
    static double toldAt = 0;
    const float last = g_lg.calLast;
    if (last >= 0.f && v > last + 0.001f && v - last <= 400.f) {
        // only the part above Gain Starts At
        const float counted = std::max(0.f, v - std::max(last, g_lg.gainStart));
        if (counted > 0.f && lgActive(who)) {
            const float add = counted * g_lg.perCal;
            g_lg.goal[who] = std::min(100.f, g_lg.goal[who] + add);
            pending += add;
            lgTouch();
        }
    } else if (last >= 1.f && std::fabs(v) < 0.5f) {
        util::log("livegain: the day's calories went back to 0 (from %.2f)", double(last));  // the loss is decided by the sleep
    }
    if (pending > 0.f && now - toldAt >= 3.0 && who >= 0) {
        util::log("livegain: calories now %.2f: %s +%.1f%% (to %.1f%%)", double(v), whoName(who), double(pending), double(g_lg.goal[who]));
        util::toast("Live Gain: %s growing to %.0f%%", whoName(who), double(g_lg.goal[who]));
        pending = 0.f;
        toldAt = now;
    }
    g_lg.calLast = v;
}

// A meal counter (once found): each rise is one meal, worth Gain Per Meal. The game stamps a meal when eating starts and
// adds its calories 30-60 s later, so a meal stamped below Gain Starts At waits up to 90 s: if the day's calories reach
// Gain Starts At by then (that meal took her there, or she was already there), it counts.
// One meal from any source: counted at once past Gain Starts At, else held up to 90 s for its calories to land.
void lgMealEvent(int who, float meals, double now, const char* source) {
    lgFullAdd(who, meals, now);
    const bool pastStart = lgCalLive(now) && g_lg.calNow >= g_lg.gainStart - 0.01f;
    if (pastStart) {
        lgAdd(who, lgMealGain() * meals, source);
    } else {
        g_lgMealPending += meals;
        g_lgMealUntil = now + 90.0;
        util::log("livegain: %s at %.2f calories: waiting up to 90 s for the calories to reach %.0f", source, double(g_lg.calNow), double(g_lg.gainStart));
    }
}
// 1.0.0: bites, counted by the fitness script for whoever eats (one can feed the other). Each fills the belly by its food;
// past Gain Starts At (where the day's calories stop) each grows the body by its food, as calories would.
void lgBites(int w, float food, double now) {
    (void)now;
    if (food <= 0.f || !lgActive(w)) return;
    float day = 0;
    const bool known = fitness::calories(w, &day);
    if (g_lg.fullOn) {
        const float k = known ? std::min(1.f, std::max(0.25f, (day - 25.f) / 75.f)) : 1.f;  // less when she was hungry
        const float was = g_lg.full[w];
        g_lg.full[w] = std::min(100.f, was + food / g_lg.fullFood * 100.f * k);
        if (g_lg.full[w] >= was + 1.f || g_lg.full[w] >= 100.f) lgTouch();
    }
    // past the game's 125 cap only: below it the day's calories still rise, and that rise is counted already
    if (known && day >= 125.f - 0.01f && day >= g_lg.gainStart - 0.01f) {
        char why[64];
        snprintf(why, sizeof why, "%.0f food eaten past the 125-calorie cap", double(food));
        lgAdd(w, food * g_lg.perCal, why);
    }
}
void lgMeals(int who) {
    const double now = util::now();
    const bool pastStart = lgCalLive(now) && g_lg.calNow >= g_lg.gainStart - 0.01f;
    if (g_lgMealPending > 0.f) {
        if (pastStart) {
            lgAdd(who, lgMealGain() * g_lgMealPending, "a meal that reached Gain Starts At");
            g_lgMealPending = 0.f;
        } else if (now > g_lgMealUntil) {
            util::log("livegain: %.0f meal(s) didn't reach Gain Starts At %.0f (calories %.2f): not counted", double(g_lgMealPending),
                      double(g_lg.gainStart), double(g_lg.calNow));
            g_lgMealPending = 0.f;
        }
    }
    if (!g_lg.mealOn || !g_lg.mealAddr) { g_lg.mealHave = false; return; }
    float v = 0;
    if (g_lg.mealType == 1) {
        uint32_t u = 0;
        if (!lgReadU32(uintptr_t(g_lg.mealAddr), &u)) { g_lg.mealHave = false; return; }
        v = float(int32_t(u));
    } else if (!lgReadFloat(uintptr_t(g_lg.mealAddr), &v) || !std::isfinite(v)) {
        g_lg.mealHave = false;
        return;
    }
    if (g_lg.mealHave && v > g_lg.mealLast && v - g_lg.mealLast < 50.f)
        lgMealEvent(who, g_lg.mealType == 1 ? (v - g_lg.mealLast) : 1.f, now, "a meal (memory counter)");
    g_lg.mealLast = v;
    g_lg.mealHave = true;
}

// Item interactions, five times a second: the game's own "using a handheld item" task (eating a taco may be one).
// Watch Stats logs every change; with Meals From Eating on, each interaction with a learned food item is one meal.
#if defined(_WIN32) && defined(_MSC_VER)
bool lgItemRead(Entity me, BOOL* run0, BOOL* run1, uint32_t* id, uint32_t* id1, uint32_t* st) {
    __try {
        *run0 = TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION(me, FALSE);
        *run1 = TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION(me, TRUE);
        *id = uint32_t(TASK::GET_ITEM_INTERACTION_ITEM_ID(me, FALSE));
        *id1 = uint32_t(TASK::GET_ITEM_INTERACTION_ITEM_ID(me, TRUE));
        *st = uint32_t(TASK::GET_ITEM_INTERACTION_STATE(me));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
#else
bool lgItemRead(Entity me, BOOL* run0, BOOL* run1, uint32_t* id, uint32_t* id1, uint32_t* st) {
    *run0 = TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION(me, FALSE);
    *run1 = TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION(me, TRUE);
    *id = uint32_t(TASK::GET_ITEM_INTERACTION_ITEM_ID(me, FALSE));
    *id1 = uint32_t(TASK::GET_ITEM_INTERACTION_ITEM_ID(me, TRUE));
    *st = uint32_t(TASK::GET_ITEM_INTERACTION_STATE(me));
    return true;
}
#endif
bool lgIsFood(uint32_t id) { return id && std::find(g_lg.foodItems.begin(), g_lg.foodItems.end(), id) != g_lg.foodItems.end(); }
bool lgIsNotFood(uint32_t id) { return id && std::find(g_lg.notFood.begin(), g_lg.notFood.end(), id) != g_lg.notFood.end(); }
bool lgIsFoodState(uint32_t st) { return st && std::find(g_lg.foodStates.begin(), g_lg.foodStates.end(), st) != g_lg.foodStates.end(); }
void lgItems(double now, int who) {
    if ((!g_lgWatch && !g_lg.itemMeals && !ui::isOpen()) || g_lgItBad || who < 0) return;
    if (now < g_lgItAt) return;
    g_lgItAt = now + 0.2;
    const Ped me = game::me();
    if (!game::exists(me)) return;
    BOOL r0 = FALSE, r1 = FALSE;
    uint32_t id0 = 0, id1 = 0, st = 0;
    if (!lgItemRead(me, &r0, &r1, &id0, &id1, &st)) {
        g_lgItBad = true;
        util::log("livegain item: reading the item interaction faulted: switched off for this session");
        return;
    }
    const uint32_t id = id0 ? id0 : id1;
    const bool run = r0 || r1;
    if (g_lgWatch && (run != g_lgItRun || id != g_lgItId || st != g_lgItState))
        util::log("livegain item: running %d/%d item %08X/%08X state %08X (calories %.2f)", int(r0 != 0), int(r1 != 0), id0, id1, st,
                  double(g_lg.calNow));
    if (id) { g_lgItLast = id; g_lgItLastAt = now; }
    if (run && st && std::find(g_lgItStates.begin(), g_lgItStates.end(), st) == g_lgItStates.end() && g_lgItStates.size() < 32)
        g_lgItStates.push_back(st);
    if (run && !g_lgItRun) {  // an interaction began
        g_lgItStart = now;
        g_lgItFood = g_lgItAnyId = false;
        g_lgItFoodId = 0;
        g_lgItCurId = 0;
    }
    if (run && id) {
        g_lgItAnyId = true;
        g_lgItCurId = id;
        if (lgIsFood(id)) g_lgItFood = true, g_lgItFoodId = id;
    }
    if (!run && g_lgItRun) {  // an interaction finished: counted if it was food and she ate it; kept 15 s for Learn Food Item
        int bites = 0;
        bool learnedState = false;
        for (uint32_t x : g_lgItStates) {
            if (std::find(std::begin(kHoldStates), std::end(kHoldStates), x) == std::end(kHoldStates)) ++bites;
            if (lgIsFoodState(x)) learnedState = true;
        }
        // Any Food: every item she takes bites of, unless marked Not Food. Learned Only: a learned item id, or the learned
        // states when the game gave no id at all.
        const bool blocked = lgIsNotFood(g_lgItCurId);
        const bool food = !blocked && (g_lg.foodMode == 0 || g_lgItFood || (!g_lgItAnyId && learnedState));
        const bool eaten = bites >= kMinBiteStates;
        if (g_lgWatch || (g_lg.itemMeals && (food || blocked)))
            util::log("livegain item: item %08X finished after %.1f s, %d bite state(s): %s", g_lgItCurId, now - g_lgItStart, bites,
                      blocked ? "marked Not Food" : !food ? "not a learned food" : eaten ? (g_lgItFood ? "eaten (learned food)" : "eaten (any food)")
                                                                                 : "not eaten (put down?)");
        if (g_lg.itemMeals && food && eaten && !fitness::bitesOn()) {  // (1.0.0: counted by bites when they can be)
            const float goal0 = g_lg.goal[who], pend0 = g_lgMealPending, full0 = g_lg.full[who];
            lgMealEvent(who, 1.f, now, g_lgItCurId ? util::fmt("finished item %08X", g_lgItCurId).c_str() : "finished eating");
            g_lgLastMeal.who = who, g_lgLastMeal.id = g_lgItCurId, g_lgLastMeal.at = now;
            g_lgLastMeal.goal = g_lg.goal[who] - goal0, g_lgLastMeal.pend = g_lgMealPending - pend0, g_lgLastMeal.full = g_lg.full[who] - full0;
        }
        g_lgItDoneId = g_lgItCurId;
        g_lgItLastStates = g_lgItStates;
        g_lgItLastAt = now;
        g_lgItStates.clear();
    }
    g_lgItRun = run, g_lgItId = id, g_lgItState = st;
}

// Watch Stats also logs the dwords around the calorie value when they change (a value that changes all the time is
// dropped after 20 changes), to find what moves when she eats past the cap.
void lgNeighbours(double now) {
    if (!g_lgWatch || !lgCalLive(now)) { g_lgNbHave = false; return; }
    if (now < g_lgNbAt) return;
    g_lgNbAt = now + 0.5;
    const uintptr_t base = uintptr_t(g_lg.calAddr) - 0xC0;
    uint32_t cur[kLgNb];
    for (int i = 0; i < kLgNb; ++i)
        if (!lgReadU32(base + uintptr_t(i) * 4, &cur[i])) { g_lgNbHave = false; return; }
    if (g_lgNbHave) {
        std::string ch;
        int n = 0;
        for (int i = 0; i < kLgNb && n < 24; ++i) {
            if (cur[i] == g_lgNb[i] || g_lgNbChanges[i] > 20) continue;
            if (++g_lgNbChanges[i] > 20) { ch += util::fmt(" [%+d: keeps changing, dropped]", i * 4 - 0xC0); continue; }
            float a, b;
            memcpy(&a, &g_lgNb[i], 4);
            memcpy(&b, &cur[i], 4);
            ch += util::fmt(" [%+d: %u->%u | %g->%g]", i * 4 - 0xC0, g_lgNb[i], cur[i], double(a), double(b));
            ++n;
        }
        if (!ch.empty()) util::log("livegain nb (calories %.2f):%s", double(g_lg.calNow), ch.c_str());
    } else {
        memset(g_lgNbChanges, 0, sizeof g_lgNbChanges);
        util::log("livegain nb: watching %d dwords around %llX", kLgNb, (unsigned long long)g_lg.calAddr);
    }
    memcpy(g_lgNb, cur, sizeof cur);
    g_lgNbHave = true;
}

// One rank, guarded: a slot the game faults on is switched off for the session instead of taking the game down.
bool g_lgBad[kLgSlots] = {};
#if defined(_WIN32) && defined(_MSC_VER)
int lgRankRaw(Entity e, int slot, bool* fault) {
    __try {
        return ATTRIBUTE::GET_ATTRIBUTE_RANK(e, slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *fault = true;
        return 0;
    }
}
#else
int lgRankRaw(Entity e, int slot, bool* fault) { (void)fault; return ATTRIBUTE::GET_ATTRIBUTE_RANK(e, slot); }
#endif

// Twice a second while watching or a trigger slot is set: the played character's attribute ranks 0..35.
// Watching logs every change ("livegain watch:"); a rise of the trigger slot raises the weight goal.
void lgPoll(double now, int who) {
    if (!g_lgWatch && g_lg.trigSlot < 0) return;
    if (now < g_lgPollAt) return;
    g_lgPollAt = now + 0.5;
    if (who < 0) { g_lgRankWho = -1; return; }
    const Ped me = game::me();
    if (!game::exists(me)) return;
    int r[kLgSlots];
    for (int i = 0; i < kLgSlots; ++i) {
        if (g_lgBad[i]) { r[i] = g_lgRank[i]; continue; }
        bool fault = false;
        r[i] = lgRankRaw(me, i, &fault);
        if (fault) {
            g_lgBad[i] = true;
            r[i] = g_lgRank[i];
            util::log("livegain watch: reading attribute slot %d faulted: skipped from now on", i);
        }
    }
    if (g_lgRankWho != who) {
        if (g_lgWatch) {
            std::string all;
            for (int i = 0; i < kLgSlots; ++i) all += util::fmt(" %d:%d", i, r[i]);
            util::log("livegain watch: %s's ranks:%s", whoName(who), all.c_str());
        }
    } else {
        std::string ch;
        for (int i = 0; i < kLgSlots; ++i) {
            if (r[i] == g_lgRank[i]) continue;
            if (g_lgWatch) ch += util::fmt(" %d:%d->%d", i, g_lgRank[i], r[i]);
            if (i == g_lg.trigSlot && r[i] > g_lgRank[i] && lgActive(who) && !lgCalLive(now)) {
                const float add = g_lg.perPoint * float(r[i] - g_lgRank[i]);
                g_lg.goal[who] = std::min(100.f, g_lg.goal[who] + add);
                lgTouch();
                util::log("livegain: slot %d rose %d -> %d: %s +%.1f%% (to %.0f%%)", i, g_lgRank[i], r[i], whoName(who), double(add), double(g_lg.goal[who]));
                util::toast("Live Gain: %s growing to %.0f%%", whoName(who), double(g_lg.goal[who]));
            }
        }
        if (!ch.empty()) util::log("livegain watch: %s:%s", whoName(who), ch.c_str());
    }
    memcpy(g_lgRank, r, sizeof r);
    g_lgRankWho = who;
}

// ============================================================================================
//  The game (build 1.0.2.1, MSVC builds only)
// ============================================================================================
bool g_simOn = false;          // the simulator: the menu acts as if the game were there (no game access)
int g_simWho = LUCIA;
std::string g_why;             // why the body controls can't run ("" when they can)
std::string g_poseWhy;         // why face / fit / bounce / standing can't run
int g_state = 0;               // 0 not checked, 1 usable, -1 not usable

#if defined(_WIN32) && defined(_MSC_VER)
constexpr uint32_t kImageSize = 0x0B06D000u;
constexpr uint32_t kEntityFromId = 0x04D9FA40, kSetParam = 0x04F95310;
constexpr uint32_t kBoneIndex = 0x000746E0, kSkelUpdate = 0x04DA4DB0, kSkelPose = 0x04DA5740;
constexpr uint32_t kWorldPos = 0x04FB4F10, kWorldRot = 0x05129280;
constexpr uint32_t kCopyJob = 0x048ADB00, kPoseJob = 0x048AB3F0, kPoseJobRet = 0x048AB43B;
constexpr uint32_t kType3 = 0x0ABC3B18, kType1 = 0x099A9FE8, kType2 = 0x0A95DF30;
constexpr uint32_t kBodyDof = 0x2DEEFADD;
constexpr size_t kEcsOff = 0x9C;
struct Sig { uint32_t rva; uint8_t n; uint8_t b[24]; };
const Sig kCoreSigs[] = {
    {kEntityFromId, 16, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x48, 0x8B}},
    {kSetParam, 16, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x58}},
};
const Sig kPoseSigs[] = {
    {kBoneIndex, 16, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38}},
    {kSkelUpdate, 16, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x8B, 0x81, 0xD4, 0x01, 0x00, 0x00, 0x85, 0xC0, 0x7E, 0x4A}},
    {kWorldPos, 16, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x68, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x50, 0x41, 0x83, 0xF8, 0xFF}},
    {kWorldRot, 16, {0x56, 0x57, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00, 0xC5, 0x78, 0x29, 0x8C, 0x24, 0x80, 0x00}},
};
// The hooked routines' first whole instructions (what the stub runs before jumping on).
const Sig kPoseRoutine = {kSkelPose, 19, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00}};
const Sig kCopyRoutine = {kCopyJob, 16, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38}};
const Sig kPoseJobRoutine = {kPoseJob, 15, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x41, 0x40}};

uintptr_t g_base = 0;

bool peek(uintptr_t a, void* out, size_t n) {
    __try {
        memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T> bool rd(uintptr_t a, T& v) { return a > 0x10000 && peek(a, &v, sizeof(T)); }
bool readable(uintptr_t a, size_t n) {
    if (a < 0x10000 || !n) return false;
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        return false;
    return a + n <= reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
}
uint32_t g_imageSize = kImageSize;  // the mapped image's size (larger under some native launchers)
bool inImage(uintptr_t a) { return a >= g_base && a < g_base + g_imageSize; }
bool sigOk(const Sig& s) {
    uint8_t now[24] = {};
    return g_base && peek(g_base + s.rva, now, s.n) && memcmp(now, s.b, s.n) == 0;
}
bool writeFloat(uintptr_t a, float v) {
    if (!readable(a, 4)) return false;
    __try {
        *reinterpret_cast<volatile float*>(a) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool check() {
    if (g_state) return g_state > 0;
    g_state = -1;
    g_base = reinterpret_cast<uintptr_t>(getGameBase());
    // 0.2.3: no image size check. Launchers that run a native game (Vodka Continued's Native renderer, LarpSandwich and
    // others) map 1.0.2.1 at another size; the build stamp and the bytes at each address decide (as Kerosene since #532).
    uint32_t pe = 0, stamp = 0;
    if (!g_base || !rd(g_base + 0x3C, pe) || pe < 0x40 || pe > 0x1000 || !rd(g_base + pe + 8, stamp)) {
        g_why = "the game image can't be read";
        util::log("bodyshape: locked: the game image at %llX can't be read", (unsigned long long)g_base);
        return false;
    }
    uint32_t size = 0;
    if (rd(g_base + pe + 0x18 + 0x38, size) && size > kImageSize) g_imageSize = size;
    if (stamp != BK_GAME_BUILD) {
        g_why = "needs game build 1.0.2.1";
        util::log("bodyshape: locked: game build stamp %08X, BodyKit needs %08X (1.0.2.1)", stamp, BK_GAME_BUILD);
        return false;
    }
    for (const Sig& s : kCoreSigs)
        if (!sigOk(s)) {
            g_why = "the game's body-shape routines aren't where 1.0.2.1 has them";
            util::log("bodyshape: locked: the bytes at RVA %08X don't match", s.rva);
            return false;
        }
    g_poseWhy.clear();
    for (const Sig& s : kPoseSigs)
        if (!sigOk(s)) {
            g_poseWhy = "the game's skeleton routines aren't where 1.0.2.1 has them";
            util::log("bodyshape: face, fit, bounce and standing locked: the bytes at RVA %08X don't match", s.rva);
            break;
        }
    g_state = 1;
    util::log("bodyshape: bound (image %llX)%s", (unsigned long long)g_base, g_poseWhy.empty() ? "" : "; pose features off");
    return true;
}

// ---- body controls ------------------------------------------------------------------------
std::atomic<bool> g_coreFault{false};
uintptr_t guardedEntity(uint32_t id) {
    __try {
        return reinterpret_cast<uintptr_t (*)(uint32_t)>(g_base + kEntityFromId)(id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_coreFault = true;
        return 0;
    }
}
bool guardedSet(uintptr_t store, uint32_t id, float v) {
    __try {
        reinterpret_cast<void (*)(uintptr_t, uint32_t, float)>(g_base + kSetParam)(store, id, v);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_coreFault = true;
        return false;
    }
}
// A component of an object by its type: six candidate slots at +0x18 + type * 6, 0x1E meaning none; the slot's
// pointer is at +0xA0 + slot * 8.
uintptr_t component(uintptr_t obj, size_t type) {
    for (int k = 0; k < 6; ++k) {
        uint8_t s = 0;
        if (!rd(obj + 0x18 + type * 6 + k, s)) return 0;
        if (s != 0x1E) {
            uintptr_t v = 0;
            return rd(obj + 0xA0 + size_t(s) * 8, v) ? v : 0;
        }
    }
    return 0;
}
uintptr_t storeOf(uintptr_t ped) {
    uint32_t ecs = 0;
    if (!ped || !rd(ped + kEcsOff, ecs) || !ecs) return 0;
    const uintptr_t ent = guardedEntity(ecs);
    uint8_t t3 = 0, t1 = 0, t2 = 0;
    if (!ent || !rd(g_base + kType3, t3) || !rd(g_base + kType1, t1) || !rd(g_base + kType2, t2)) return 0;
    const uintptr_t x = component(ent, t3);
    uintptr_t obj = 0, c = 0, s = 0;
    if (!x || !rd(x + 8, obj) || !obj) return 0;
    const uintptr_t a = component(obj, t1);
    uint8_t i = 0xFF;
    if (!a || !rd(a + 0x18, c) || !c || !rd(c + 0xC0 + t2, i) || i == 0xFF || !rd(c + 0x10 + size_t(i) * 8, s)) return 0;
    return s;
}
struct Dof { uint32_t id; float value; bool has; };
void dofsOf(uintptr_t s, std::vector<Dof>& out) {
    out.clear();
    uintptr_t list = 0, frame = 0;
    uint32_t n = 0;
    if (!s || !rd(s + 0x20, list) || !rd(s + 0x50, n) || n == 0 || n > 50000) return;
    rd(s + 0x68, frame);
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t id = 0, ty = 0;
        uint16_t slot = 0;
        if (!rd(list + k * 12, id) || !rd(list + k * 12 + 4, ty) || !rd(list + k * 12 + 0xA, slot)) break;
        if (ty != kBodyDof) continue;
        Dof d{id, 0.f, false};
        if (frame) d.has = rd(frame + size_t(slot) * 4, d.value) && std::isfinite(d.value);
        out.push_back(d);
    }
}

// ---- size ---------------------------------------------------------------------------------
// The four matrices that hold the size; only the ones that look like the ped's (same place, a size pair) are written.
bool sizeSet(uintptr_t ped, float want, float* old = nullptr) {
    float pm[16];
    if (!ped || !peek(ped + 0x40, pm, sizeof pm)) return false;
    uintptr_t oa = 0, ob = 0;
    rd(ped + 0x28, oa);
    rd(ped + 0x38, ob);
    const uintptr_t mats[4] = {ped + 0x40, oa > 0x10000 ? oa + 0x160 : 0, oa > 0x10000 ? oa + 0x1E0 : 0, ob > 0x10000 ? ob + 0x50 : 0};
    bool wrote = false;
    for (int k = 0; k < 4; ++k) {
        float m[16];
        if (!mats[k] || !readable(mats[k], sizeof m) || !peek(mats[k], m, sizeof m)) continue;
        const float w1 = m[7], w2 = m[11];
        if (!std::isfinite(w1) || !std::isfinite(w2) || std::fabs(w1) > 0.3f || std::fabs(w2) > 0.3f || std::fabs(w1 - w2) > 1e-5f) continue;
        if (std::fabs(m[12] - pm[12]) > 1.f || std::fabs(m[13] - pm[13]) > 1.f || std::fabs(m[14] - pm[14]) > 1.f) continue;
        if (k == 0 && old) *old = w1;
        if (std::fabs(w1 - want) < 1e-5f) continue;
        if (writeFloat(mats[k] + 0x1C, want) && writeFloat(mats[k] + 0x2C, want)) wrote = true;
    }
    return wrote;
}
float sizeNow(uintptr_t ped) {
    float m[16];
    if (!ped || !peek(ped + 0x40, m, sizeof m) || !std::isfinite(m[7]) || std::fabs(m[7]) > 0.3f || std::fabs(m[7] - m[11]) > 1e-5f) return 0.f;
    return 1.f + m[7];
}

// ============================================================================================
//  The pose hook
// ============================================================================================
constexpr uint64_t kPoseMagic = 0x3145534F50544B42ull;     // "BKTPOSE1" (BodyKit's own: never Kerosene's stub)
constexpr uint64_t kCopyMagic = 0x3259504F43544B42ull;     // "BKTCOPY2"
constexpr uint64_t kPoseJobMagic = 0x33424F4A50544B42ull;  // "BKTPJOB3"
struct Hook {
    uint64_t magic;
    uint64_t target;
    void* volatile cb;          // void (*)(uintptr_t first argument), or null
    volatile LONG busy;         // threads inside the callback
    uint32_t installed;
    uint8_t saved[24];
    uint64_t tramp;             // address of tramp (for the stub's indirect call)
    RUNTIME_FUNCTION rf;
    uint8_t unwind[12];
    uint8_t stub[0x60];
    uint8_t trampCode[0x40];
};
struct HookSite { const char* what; const char* env; uint64_t magic; const Sig* sig; Hook* h; };
HookSite g_sites[3] = {
    {"pose", "BODYKIT_POSE_HOOK", kPoseMagic, &kPoseRoutine, nullptr},
    {"copy job", "BODYKIT_COPY_HOOK", kCopyMagic, &kCopyRoutine, nullptr},
    {"pose job", "BODYKIT_POSEJOB_HOOK", kPoseJobMagic, &kPoseJobRoutine, nullptr},
};
enum { H_POSE, H_COPY, H_POSEJOB };

void emit(uint8_t*& p, std::initializer_list<uint8_t> b) { for (uint8_t x : b) *p++ = x; }
void rel32(uint8_t*& p, const volatile void* target) {
    const int32_t r = int32_t(reinterpret_cast<intptr_t>(const_cast<void*>(target)) - reinterpret_cast<intptr_t>(p + 4));
    memcpy(p, &r, 4);
    p += 4;
}
// The stub: push rbx; push rsi; sub rsp,28h; mov rbx,rcx; call [tramp] (the routine's first bytes, then on into it);
// mov rsi,rax; lock inc [busy]; mov rax,[cb]; if rax: mov rcx,rbx; call rax; lock dec [busy]; mov rax,rsi; return.
// rdx, r8 and r9 reach the routine untouched (it takes no stack arguments: checked in the executable).
void buildHook(Hook* h, uintptr_t target, size_t patch, uint64_t magic) {
    memset(h, 0, sizeof *h);
    h->magic = magic;
    h->target = target;
    memcpy(h->saved, reinterpret_cast<const void*>(target), patch);
    uint8_t* t = h->trampCode;
    memcpy(t, h->saved, patch);
    t += patch;
    emit(t, {0xFF, 0x25, 0, 0, 0, 0});
    const uint64_t back = target + patch;
    memcpy(t, &back, 8);
    h->tramp = reinterpret_cast<uint64_t>(h->trampCode);
    uint8_t* p = h->stub;
    emit(p, {0x53, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCB});
    emit(p, {0xFF, 0x15});
    rel32(p, &h->tramp);
    emit(p, {0x48, 0x89, 0xC6, 0xF0, 0xFF, 0x05});
    rel32(p, &h->busy);
    emit(p, {0x48, 0x8B, 0x05});
    rel32(p, &h->cb);
    emit(p, {0x48, 0x85, 0xC0, 0x74, 0x05, 0x48, 0x89, 0xD9, 0xFF, 0xD0});
    emit(p, {0xF0, 0xFF, 0x0D});
    rel32(p, &h->busy);
    emit(p, {0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3});
    // unwind data (push rbx, push rsi, sub rsp 28h), so the system and RtlVirtualUnwind can walk through the stub
    const uint8_t uw[12] = {0x01, 0x06, 0x03, 0x00, 0x06, 0x42, 0x02, 0x60, 0x01, 0x30, 0x00, 0x00};
    memcpy(h->unwind, uw, sizeof uw);
    const auto base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = DWORD(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress = DWORD(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData = DWORD(reinterpret_cast<uintptr_t>(h->unwind) - base);
}
// Writes n bytes over code while every other thread is held, and only if none of them is inside the first `guard`
// bytes. Nothing in the held part allocates or takes a lock. Returns the threads held, or -1/-2/-3.
int patchCode(uintptr_t target, const uint8_t* bytes, size_t n, size_t guard) {
    HANDLE th[1024];
    char held[1024] = {};
    int count = 0;
    const DWORD pid = GetCurrentProcessId(), me = GetCurrentThreadId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    if (Thread32First(snap, &te))
        do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != me && count < 1024)
                if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID)) th[count++] = h;
        } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    int result = 0;
    for (int i = 0; i < count; ++i) held[i] = SuspendThread(th[i]) != DWORD(-1);
    for (int i = 0; i < count && result == 0; ++i) {
        if (!held[i]) continue;
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(th[i], &c) && c.Rip >= target && c.Rip < target + guard) result = -2;
    }
    if (result == 0) {
        DWORD old = 0;
        if (VirtualProtect(reinterpret_cast<void*>(target), n, PAGE_EXECUTE_READWRITE, &old)) {
            memcpy(reinterpret_cast<void*>(target), bytes, n);
            VirtualProtect(reinterpret_cast<void*>(target), n, old, &old);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), n);
            result = 1;
        } else
            result = -3;
    }
    for (int i = 0; i < count; ++i) {
        if (held[i]) ResumeThread(th[i]);
        CloseHandle(th[i]);
    }
    return result == 1 ? count : result;
}
// A stub put in place by an earlier Kerosene in this game (before an Insert reload): found by its address, kept in
// the process environment.
Hook* findHook(const HookSite& s) {
    char v[40] = {};
    if (!GetEnvironmentVariableA(s.env, v, sizeof v)) return nullptr;
    const auto a = uintptr_t(_strtoui64(v, nullptr, 16));
    Hook probe{};
    if (a < 0x10000 || !readable(a, sizeof(Hook)) || !peek(a, &probe, sizeof probe) || probe.magic != s.magic || probe.target != g_base + s.sig->rva)
        return nullptr;
    return reinterpret_cast<Hook*>(a);
}
// Our jump: jmp [rip+0] to the stub, the rest nops.
void jumpBytes(const Hook* h, uint8_t* out, size_t n) {
    memset(out, 0x90, n);
    out[0] = 0xFF, out[1] = 0x25;
    out[2] = out[3] = out[4] = out[5] = 0;
    const uint64_t to = reinterpret_cast<uint64_t>(h->stub);
    memcpy(out + 6, &to, 8);
}
// "" or why not.
std::string installHook(int which) {
    HookSite& s = g_sites[which];
    if (!s.h) s.h = findHook(s);
    const uintptr_t target = g_base + s.sig->rva;
    if (s.h && s.h->installed) {
        uint8_t want[24], now[24] = {};
        jumpBytes(s.h, want, s.sig->n);
        if (peek(target, now, s.sig->n) && memcmp(now, want, s.sig->n) == 0) return "";
        return std::string("the game's ") + s.what + " routine was changed by something else";
    }
    if (!sigOk(*s.sig)) return std::string("the game's ") + s.what + " routine isn't what 1.0.2.1 has (another mod may hook it)";
    if (!s.h) {
        auto* h = static_cast<Hook*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!h) return "no memory for the stub";
        buildHook(h, target, s.sig->n, s.magic);
        FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
        if (!RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h))) util::log("bodyshape: %s stub: unwind data not registered (continuing)", s.what);
        char v[40];
        snprintf(v, sizeof v, "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
        SetEnvironmentVariableA(s.env, v);
        s.h = h;
    }
    uint8_t jmp[24];
    jumpBytes(s.h, jmp, s.sig->n);
    int r = -2;
    for (int tries = 0; tries < 20 && r == -2; ++tries) r = patchCode(target, jmp, s.sig->n, s.sig->n);
    if (r < 0) return r == -1 ? "could not list the game's threads" : r == -2 ? "a game thread stayed inside the routine" : "the game's code can't be changed";
    s.h->installed = 1;
    util::log("bodyshape: %s hook in place at %p (stub %p, %d threads held for the write)", s.what, reinterpret_cast<void*>(target), static_cast<void*>(s.h->stub), r);
    return "";
}
void attach(int which, void (*cb)(uintptr_t)) {
    Hook* h = g_sites[which].h;
    if (h && h->installed) InterlockedExchangePointer(&h->cb, reinterpret_cast<void*>(cb));
}
void detachAll(bool wait) {
    for (HookSite& s : g_sites) {
        if (!s.h) s.h = findHook(s);
        if (s.h) InterlockedExchangePointer(&s.h->cb, nullptr);
    }
    if (!wait) return;
    for (HookSite& s : g_sites)
        if (s.h)
            for (int i = 0; i < 2000 && s.h->busy > 0; ++i) Sleep(1);
}

// ---- the pause menu's weight (0.3.0) --------------------------------------------------------
// From Heavy Weight (sweetbellly, GPL-3.0-or-later, github.com/sweetbellly/heavy-weight-kerosene): the "Jason & Lucia"
// page's WEIGHT isn't a stat. The story script has fixed pounds per body type (Lucia 120 to 155, Jason 200 to 237) and
// has the game make a text of it: label F180DAF4 with the number as its one argument, by the routine at game+037589B0
// (one argument, ctx: +0 args; args +8 the label, +0x10 the values; values +8 how many, +0x28 the first: a box whose type
// (+0) has 8000000B at +0x1C for a whole number, the number at box+8). The number is changed on the way in and put back
// after: weight = the game's + progress * (Full Weight - the game's). Which of the two it is: under 165 lb, Lucia.
// BodyKit's stub calls a callback before and after the routine; the routine's first 14 bytes are whole instructions,
// none tied to their place (the flags the next one reads are left as they are).
constexpr uint32_t kMakeText = 0x037589B0, kWeightLabel = 0xF180DAF4u;
const Sig kMakeTextRoutine = {kMakeText, 18, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x44,
                                              0x48, 0x8D}};
constexpr size_t kTextPatch = 14;
constexpr uint64_t kTextMagic = 0x34545854504B4254ull;  // "TBKPTXT4"
struct TextHook {
    uint64_t magic;
    uint64_t target;
    void* volatile pre;   // void (*)(uintptr_t ctx), or null
    void* volatile post;
    volatile LONG busy;
    uint32_t installed;
    uint64_t tramp;
    RUNTIME_FUNCTION rf;
    uint8_t unwind[12];
    uint8_t stub[0x80];
    uint8_t trampCode[0x40];
    uint8_t chain[16];    // 1.0.0: in front of another mod's hook (VISE's 5-byte jmp): jmp [rip] to our stub
    uint32_t chained;
};
TextHook* g_text = nullptr;
// Memory within a jmp rel32 of `to` (for the chain block)
uint8_t* allocNear(uintptr_t to, size_t n) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity, reach = 0x7FF00000u;
    for (int dir : {-1, 1})
        for (uintptr_t a = (to & ~(gran - 1)) + (dir > 0 ? gran : 0), steps = 0; steps < reach / gran; ++steps, a = dir > 0 ? a + gran : a - gran) {
            if (a < uintptr_t(si.lpMinimumApplicationAddress) || a > uintptr_t(si.lpMaximumApplicationAddress)) break;
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) || mbi.State != MEM_FREE || mbi.RegionSize < n) continue;
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(a), n, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return static_cast<uint8_t*>(p);
        }
    return nullptr;
}
std::string g_textWhy;
// The stub: push rbx; push rsi; sub rsp,28h; mov rbx,rcx; lock inc [busy]; pre(rbx) if set; call [tramp](rbx); mov rsi,rax;
// post(rbx) if set; lock dec [busy]; mov rax,rsi; return.
void buildTextHook(TextHook* h, uintptr_t target) {
    memset(h, 0, sizeof *h);
    h->magic = kTextMagic;
    h->target = target;
    uint8_t* t = h->trampCode;
    memcpy(t, reinterpret_cast<const void*>(target), kTextPatch);
    t += kTextPatch;
    emit(t, {0xFF, 0x25, 0, 0, 0, 0});
    const uint64_t back = target + kTextPatch;
    memcpy(t, &back, 8);
    h->tramp = reinterpret_cast<uint64_t>(h->trampCode);
    uint8_t* p = h->stub;
    emit(p, {0x53, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCB});
    emit(p, {0xF0, 0xFF, 0x05});
    rel32(p, &h->busy);
    emit(p, {0x48, 0x8B, 0x05});
    rel32(p, &h->pre);
    emit(p, {0x48, 0x85, 0xC0, 0x74, 0x05, 0x48, 0x89, 0xD9, 0xFF, 0xD0});
    emit(p, {0x48, 0x89, 0xD9, 0xFF, 0x15});
    rel32(p, &h->tramp);
    emit(p, {0x48, 0x89, 0xC6, 0x48, 0x8B, 0x05});
    rel32(p, &h->post);
    emit(p, {0x48, 0x85, 0xC0, 0x74, 0x05, 0x48, 0x89, 0xD9, 0xFF, 0xD0});
    emit(p, {0xF0, 0xFF, 0x0D});
    rel32(p, &h->busy);
    emit(p, {0x48, 0x89, 0xF0, 0x48, 0x83, 0xC4, 0x28, 0x5E, 0x5B, 0xC3});
    const uint8_t uw[12] = {0x01, 0x06, 0x03, 0x00, 0x06, 0x42, 0x02, 0x60, 0x01, 0x30, 0x00, 0x00};
    memcpy(h->unwind, uw, sizeof uw);
    const auto base = reinterpret_cast<uintptr_t>(h);
    h->rf.BeginAddress = DWORD(reinterpret_cast<uintptr_t>(h->stub) - base);
    h->rf.EndAddress = DWORD(reinterpret_cast<uintptr_t>(p) - base);
    h->rf.UnwindData = DWORD(reinterpret_cast<uintptr_t>(h->unwind) - base);
}
TextHook* findTextHook() {
    char v[40] = {};
    if (!GetEnvironmentVariableA("BODYKIT_TEXT_HOOK", v, sizeof v)) return nullptr;
    const auto a = uintptr_t(_strtoui64(v, nullptr, 16));
    TextHook probe{};
    if (a < 0x10000 || !readable(a, sizeof(TextHook)) || !peek(a, &probe, sizeof probe) || probe.magic != kTextMagic || probe.target != g_base + kMakeText)
        return nullptr;
    return reinterpret_cast<TextHook*>(a);
}
// What the callbacks use (set by the script each frame; read on whatever thread makes the text)
std::atomic<int> g_pwOn[2] = {{0}, {0}};
std::atomic<float> g_pwProg[2] = {{0.f}, {0.f}}, g_pwFull[2] = {{0.f}, {0.f}};
std::atomic<int> g_pwFrom{0}, g_pwTo{0};
// The number changed for each text in flight: put back after the routine
struct PwSlot { volatile uintptr_t ctx; uintptr_t at; uint32_t own; };
PwSlot g_pwSlots[8];
bool putU32(uintptr_t a, uint32_t v) {
    __try {
        *reinterpret_cast<volatile uint32_t*>(a) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
int pwWeight(int lb) {
    if (lb < 100 || lb > 290) return lb;
    const int w = lb < 165 ? LUCIA : JASON;
    if (!g_pwOn[w].load()) return lb;
    const float full = g_pwFull[w].load(), prog = g_pwProg[w].load();
    if (full <= float(lb)) return lb;
    return int(std::lround(float(lb) + (full - float(lb)) * std::min(1.f, std::max(0.f, prog / 100.f))));
}
void textPre(uintptr_t ctx) {
    uintptr_t args = 0, values = 0, box = 0, type = 0;
    uint32_t label = 0, n = 0, kind = 0;
    int32_t own = 0;
    if (!rd(ctx, args) || !rd(args + 8, label) || label != kWeightLabel || !rd(args + 0x10, values) || !rd(values + 8, n) || n != 1) return;
    if (!rd(values + 0x28, box) || !rd(box, type) || !rd(type + 0x1C, kind) || kind != 0x8000000Bu || !rd(box + 8, own)) return;
    const int v = pwWeight(own);
    g_pwFrom.store(own);
    g_pwTo.store(v);
    if (v == own) return;
    for (PwSlot& sl : g_pwSlots)
        if (InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&sl.ctx), reinterpret_cast<void*>(ctx), nullptr) == nullptr) {
            sl.at = box + 8, sl.own = uint32_t(own);
            if (!putU32(box + 8, uint32_t(v))) InterlockedExchangePointer(reinterpret_cast<void* volatile*>(&sl.ctx), nullptr);
            return;
        }
}
void textPost(uintptr_t ctx) {
    for (PwSlot& sl : g_pwSlots)
        if (sl.ctx == ctx) {
            putU32(sl.at, sl.own);
            InterlockedExchangePointer(reinterpret_cast<void* volatile*>(&sl.ctx), nullptr);
            return;
        }
}
// "" or why not
std::string installTextHook() {
    if (!g_text) g_text = findTextHook();
    const uintptr_t target = g_base + kMakeText;
    if (g_text && g_text->installed) {
        uint8_t now[2] = {};
        if (peek(target, now, 2) && ((now[0] == 0xFF && now[1] == 0x25) || (g_text->chained && now[0] == 0xE9))) return "";
        return "the game's text routine was changed by something else";
    }
    if (!sigOk(kMakeTextRoutine)) {
        // 1.0.0, after Heavy Weight: another mod's 5-byte jmp in front (VISE's), the rest as the game has it: ours goes in
        // front of it, and our stub goes on to where that jmp led (theirs, then the game's)
        uint8_t cur[18] = {};
        if (!peek(target, cur, sizeof cur) || cur[0] != 0xE9 || memcmp(cur + 5, kMakeTextRoutine.b + 5, sizeof cur - 5) != 0)
            return "the game's text routine isn't what 1.0.2.1 has (another mod may hook it)";
        int32_t rel = 0;
        memcpy(&rel, cur + 1, 4);
        const uintptr_t next = target + 5 + intptr_t(rel);
        auto* h = reinterpret_cast<TextHook*>(allocNear(target, 0x1000));
        if (!h) return "no memory near the game for the chain";
        buildTextHook(h, target);
        h->tramp = next;
        h->chained = 1;
        h->chain[0] = 0xFF, h->chain[1] = 0x25;
        memset(h->chain + 2, 0, 4);
        const uint64_t to = reinterpret_cast<uint64_t>(h->stub);
        memcpy(h->chain + 6, &to, 8);
        FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
        if (!RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h))) util::log("livegain: text stub: unwind data not registered (continuing)");
        const int64_t d = int64_t(reinterpret_cast<uintptr_t>(h->chain)) - int64_t(target + 5);
        if (d < INT32_MIN || d > INT32_MAX) return "no memory near the game for the chain";
        uint8_t jmp[5] = {0xE9};
        const int32_t d32 = int32_t(d);
        memcpy(jmp + 1, &d32, 4);
        int r = -2;
        for (int tries = 0; tries < 20 && r == -2; ++tries) r = patchCode(target, jmp, 5, 5);
        if (r < 0) return "the game's text routine can't be changed";
        char v[40];
        snprintf(v, sizeof v, "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
        SetEnvironmentVariableA("BODYKIT_TEXT_HOOK", v);
        g_text = h;
        h->installed = 1;
        util::log("livegain: pause menu weight hook in front of another mod's at %p", reinterpret_cast<void*>(target));
        return "";
    }
    if (!g_text) {
        auto* h = static_cast<TextHook*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!h) return "no memory for the stub";
        buildTextHook(h, target);
        FlushInstructionCache(GetCurrentProcess(), h, 0x1000);
        if (!RtlAddFunctionTable(&h->rf, 1, reinterpret_cast<DWORD64>(h))) util::log("livegain: text stub: unwind data not registered (continuing)");
        char v[40];
        snprintf(v, sizeof v, "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));
        SetEnvironmentVariableA("BODYKIT_TEXT_HOOK", v);
        g_text = h;
    }
    uint8_t jmp[kTextPatch];
    memset(jmp, 0x90, sizeof jmp);
    jmp[0] = 0xFF, jmp[1] = 0x25, jmp[2] = jmp[3] = jmp[4] = jmp[5] = 0;
    const uint64_t to = reinterpret_cast<uint64_t>(g_text->stub);
    memcpy(jmp + 6, &to, 8);
    int r = -2;
    for (int tries = 0; tries < 20 && r == -2; ++tries) r = patchCode(target, jmp, kTextPatch, kTextPatch);
    if (r < 0) return r == -1 ? "could not list the game's threads" : r == -2 ? "a game thread stayed inside the routine" : "the game's code can't be changed";
    g_text->installed = 1;
    util::log("livegain: pause menu weight hook in place at %p (stub %p)", reinterpret_cast<void*>(target), static_cast<void*>(g_text->stub));
    return "";
}
void textAttach(bool on) {
    if (!g_text || !g_text->installed) return;
    InterlockedExchangePointer(&g_text->pre, on ? reinterpret_cast<void*>(&textPre) : nullptr);
    InterlockedExchangePointer(&g_text->post, on ? reinterpret_cast<void*>(&textPost) : nullptr);
}
void textDetach(bool wait) {
    if (!g_text) g_text = findTextHook();
    if (!g_text) return;
    // pre first, so no number is changed that post won't put back
    InterlockedExchangePointer(&g_text->pre, nullptr);
    if (wait) for (int i = 0; i < 2000 && g_text->busy > 0; ++i) Sleep(1);
    InterlockedExchangePointer(&g_text->post, nullptr);
    if (wait) for (int i = 0; i < 2000 && g_text->busy > 0; ++i) Sleep(1);
}
// Each frame: the weights for the callbacks; the hook put in once
void pauseTick(double now) {
    for (int w = 0; w < 2; ++w) {
        const bool on = g_lg.pauseOn && lgActive(w);
        g_pwOn[w].store(on ? 1 : 0);
        g_pwProg[w].store(g_lg.prog[w]);
        g_pwFull[w].store(g_lg.fullLb[w]);
    }
    static double retryAt = 0;
    static int tries = 0;
    if (g_lg.pauseOn && g_textWhy.empty() && (!g_text || !g_text->installed || !g_text->pre) && now >= retryAt) {
        const std::string why = installTextHook();
        if (why.empty()) textAttach(true);
        else if (++tries < 4 && why.find("stayed inside") != std::string::npos) retryAt = now + 5.0;
        else {
            g_textWhy = why;
            util::log("livegain: the pause menu keeps the game's weight: %s", why.c_str());
        }
    }
    static int saidFrom = -1, saidTo = -1;
    const int f = g_pwFrom.load(), t = g_pwTo.load();
    if (f && (f != saidFrom || t != saidTo)) {
        saidFrom = f, saidTo = t;
        util::log("livegain: the pause menu's weight: %d lb shown as %d lb", f, t);
    }
}
std::string pauseTextImpl() {
    if (!g_lg.pauseOn) return "Off";
    if (!g_textWhy.empty()) return "Not available";
    const int f = g_pwFrom.load(), t = g_pwTo.load();
    if (!f) return "Open the pause menu to see it";
    return f == t ? util::fmt("%d lb (the game's)", t) : util::fmt("%d lb (game: %d lb)", t, f);
}

// ---- the skeleton ---------------------------------------------------------------------------
// A skeleton object: +0 the pose buffer (48 bytes per slot: rotation, translation, scale; locals for n slots, then the
// root and the object-space transforms, then the bone -> slot table), +0x1D0 bones of the rig, +0x1D4 all bones,
// +0x1D8 posed slots.
struct Skel {
    uintptr_t obj = 0, buf = 0;
    int n = 0;
    uint32_t count = 0, n0 = 0;
    uintptr_t slotTab() const { return buf + size_t(2 * n + 1) * 48; }
};
uintptr_t guardedGetter(uintptr_t fn, uintptr_t ctx) {
    __try {
        return reinterpret_cast<uintptr_t (*)(uintptr_t)>(fn)(ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
bool openSkel(uintptr_t ped, Skel& s) {
    s = {};
    uintptr_t vt = 0, fn = 0, parts = 0;
    if (!ped || !rd(ped, vt) || !inImage(vt) || !rd(vt + 0xA8, fn) || !inImage(fn)) return false;
    const uintptr_t obj = guardedGetter(fn, ped);
    int32_t n = 0;
    uint32_t p = 0;
    if (obj < 0x10000 || !rd(obj, s.buf) || !rd(obj + 0x14, p) || !rd(obj + 0x1D0, s.n0) || !rd(obj + 0x1D4, s.count) || !rd(obj + 0x1D8, n)) return false;
    (void)parts;
    if (n <= 0 || n > 2048 || s.count == 0 || s.count > 4096 || p == 0 || p > 48 || s.n0 > s.count) return false;
    s.n = n;
    if (!readable(s.buf, size_t(2 * n + 1) * 48 + size_t(s.count) * 4)) return false;
    s.obj = obj;
    return true;
}
int boneIndex(uintptr_t skel, const char* name) {
    int ix = -1;
    const uint32_t id = util::joaat(name);
    __try {
        if (!reinterpret_cast<bool (*)(uintptr_t, uint32_t, int*)>(g_base + kBoneIndex)(skel, id, &ix)) ix = -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ix = -1;
    }
    return ix;
}
int slotOf(const Skel& s, int bone) {
    int16_t slot = -1;
    if (bone < 0 || bone >= int(s.count) || !rd(s.slotTab() + size_t(bone) * 2, slot) || slot < 0 || slot >= s.n) return -1;
    return slot;
}
int parentOf(const Skel& s, int bone) {
    int16_t parent = -1;
    if (bone < 0) return -1;
    if (bone < int(s.n0)) {
        uintptr_t sd = 0, par0 = 0;
        if (rd(s.obj + 0x18, sd) && sd > 0x10000 && rd(sd + 0x40, par0) && par0 > 0x10000) rd(par0 + size_t(bone) * 2, parent);
    } else {
        uintptr_t par1 = 0;
        if (rd(s.obj + 0x198, par1) && par1 > 0x10000) rd(par1 + size_t(bone - s.n0) * 2, parent);
    }
    return parent;
}
struct alignas(16) V4 { float x = 0, y = 0, z = 0, w = 0; };
bool worldPos(uintptr_t skel, int bone, float* o) {
    V4 v;
    if (bone < 0) return false;
    __try {
        reinterpret_cast<void (*)(uintptr_t, V4*, int)>(g_base + kWorldPos)(skel, &v, bone);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!std::isfinite(v.x + v.y + v.z)) return false;
    o[0] = v.x, o[1] = v.y, o[2] = v.z;
    return true;
}
bool worldRot(uintptr_t skel, int bone, float* q) {
    V4 v;
    if (bone < 0) return false;
    __try {
        reinterpret_cast<void (*)(uintptr_t, V4*, int)>(g_base + kWorldRot)(skel, &v, bone);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!std::isfinite(v.x + v.y + v.z + v.w)) return false;
    q[0] = v.x, q[1] = v.y, q[2] = v.z, q[3] = v.w;
    return true;
}
inline void qrot(const float* q, const float* v, float* o) {
    const float tx = 2 * (q[1] * v[2] - q[2] * v[1]), ty = 2 * (q[2] * v[0] - q[0] * v[2]), tz = 2 * (q[0] * v[1] - q[1] * v[0]);
    const float x = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    const float y = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    const float z = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
    o[0] = x, o[1] = y, o[2] = z;
}
inline void qmul(const float* a, const float* b, float* o) {
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x, o[1] = y, o[2] = z, o[3] = w;
}
inline float vlen(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
inline void arc(const float* a, const float* b, float* q) {  // the shortest turn taking direction a to direction b
    const float la = vlen(a), lb = vlen(b);
    q[0] = q[1] = q[2] = 0, q[3] = 1;
    if (la < 1e-5f || lb < 1e-5f) return;
    const float ua[3] = {a[0] / la, a[1] / la, a[2] / la}, ub[3] = {b[0] / lb, b[1] / lb, b[2] / lb};
    const float d = ua[0] * ub[0] + ua[1] * ub[1] + ua[2] * ub[2];
    if (d < -0.999f) return;
    const float c[4] = {ua[1] * ub[2] - ua[2] * ub[1], ua[2] * ub[0] - ua[0] * ub[2], ua[0] * ub[1] - ua[1] * ub[0], 1 + d};
    const float n = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2] + c[3] * c[3]);
    if (n < 1e-6f) return;
    for (int i = 0; i < 4; ++i) q[i] = c[i] / n;
}
using UpdateFn = void (*)(uintptr_t);

// Sets are bound on the UI fiber and read by whichever game thread poses the skeleton. Three of each rotate and a set
// is rebound at most every 100 ms, so a set a pose thread still reads is never the one being filled.
template <class T> struct Ring {
    T sets[3];
    std::atomic<T*> live{nullptr};
    int next = 0;
    double boundAt = -1;
    T* fresh() { T* s = &sets[next]; next = (next + 1) % 3; *s = T{}; return s; }
};

// ---- face shape -----------------------------------------------------------------------------
struct FaceEnt { int slot = -1, bone = -1; float t[3] = {0, 0, 0}, s[3] = {1, 1, 1}, lt[3] = {}, bt[3] = {}, ls[3] = {}, bs[3] = {1, 1, 1}; bool seen = false; };
struct FaceSet { uintptr_t skel = 0; int n = 0, slots = 0; FaceEnt e[40]; };
Ring<FaceSet> g_face;
void facePose(uintptr_t skel) {
    FaceSet* S = g_face.live.load(std::memory_order_acquire);
    if (!S || S->skel != skel) return;
    const uintptr_t buf = *reinterpret_cast<uintptr_t*>(skel);
    const int n = *reinterpret_cast<int32_t*>(skel + 0x1D8);
    if (!buf || n != S->slots) return;
    for (int i = 0; i < S->n; ++i) {
        FaceEnt& e = S->e[i];
        if (e.slot < 0 || e.slot >= n) continue;
        float* d = reinterpret_cast<float*>(buf + size_t(e.slot) * 48);
        if (!e.seen || d[4] != e.lt[0] || d[5] != e.lt[1] || d[6] != e.lt[2]) e.bt[0] = d[4], e.bt[1] = d[5], e.bt[2] = d[6];  // the game's own value
        if (!e.seen || d[8] != e.ls[0] || d[9] != e.ls[1] || d[10] != e.ls[2]) e.bs[0] = d[8], e.bs[1] = d[9], e.bs[2] = d[10];
        const float nt[3] = {e.bt[0] + e.t[0], e.bt[1] + e.t[1], e.bt[2] + e.t[2]};
        const float ns[3] = {e.bs[0] * e.s[0], e.bs[1] * e.s[1], e.bs[2] * e.s[2]};
        if (!std::isfinite(nt[0] + nt[1] + nt[2] + ns[0] + ns[1] + ns[2])) continue;
        d[4] = nt[0], d[5] = nt[1], d[6] = nt[2];
        d[8] = ns[0], d[9] = ns[1], d[10] = ns[2];
        memcpy(e.lt, nt, 12), memcpy(e.ls, ns, 12);
        e.seen = true;
    }
    reinterpret_cast<UpdateFn>(g_base + kSkelUpdate)(skel);
}
// (Re)binds the face offsets to the player's skeleton; false when none could be bound.
bool faceBind(uintptr_t ped, const Shape& sh) {
    if (!anyFace(sh)) { g_face.live.store(nullptr, std::memory_order_release); return true; }
    Skel s;
    if (!openSkel(ped, s)) return false;
    auto idx = [&](const char* nm) { return boneIndex(s.obj, nm); };
    float el[3], er[3], hd[3], nk[3];
    if (!worldPos(s.obj, idx("fb_l_eyeball"), el) || !worldPos(s.obj, idx("fb_r_eyeball"), er) || !worldPos(s.obj, idx("skel_head"), hd) ||
        !worldPos(s.obj, idx("skel_neck1"), nk))
        return false;
    auto norm = [](float* v) {
        const float l = vlen(v);
        if (!(l > 1e-6f)) return false;
        v[0] /= l, v[1] /= l, v[2] /= l;
        return true;
    };
    // the head's own directions in the world right now: side (to the left), up, forward
    float side[3] = {el[0] - er[0], el[1] - er[1], el[2] - er[2]}, up[3] = {hd[0] - nk[0], hd[1] - nk[1], hd[2] - nk[2]};
    if (!norm(side)) return false;
    const float du = up[0] * side[0] + up[1] * side[1] + up[2] * side[2];
    for (int i = 0; i < 3; ++i) up[i] -= side[i] * du;
    if (!norm(up)) return false;
    float fwd[3] = {side[1] * up[2] - side[2] * up[1], side[2] * up[0] - side[0] * up[2], side[0] * up[1] - side[1] * up[0]};
    const float em[3] = {(el[0] + er[0]) / 2 - hd[0], (el[1] + er[1]) / 2 - hd[1], (el[2] + er[2]) / 2 - hd[2]};
    if (fwd[0] * em[0] + fwd[1] * em[1] + fwd[2] * em[2] < 0) fwd[0] = -fwd[0], fwd[1] = -fwd[1], fwd[2] = -fwd[2];
    const float* dir[3] = {side, up, fwd};
    FaceSet* live = g_face.live.load();
    FaceSet* S = g_face.fresh();
    S->skel = s.obj, S->slots = s.n;
    auto entry = [&](const char* bone) -> FaceEnt* {
        const int b = idx(bone), slot = slotOf(s, b);
        if (slot < 0) return nullptr;
        for (int i = 0; i < S->n; ++i)
            if (S->e[i].slot == slot) return &S->e[i];
        if (S->n >= 40) return nullptr;
        FaceEnt& e = S->e[S->n++];
        e.slot = slot, e.bone = b;
        if (live && live->skel == S->skel)  // what is known of the game's own values carries over
            for (int i = 0; i < live->n; ++i)
                if (live->e[i].slot == slot && live->e[i].seen) {
                    memcpy(e.lt, live->e[i].lt, 12), memcpy(e.bt, live->e[i].bt, 12), memcpy(e.ls, live->e[i].ls, 12), memcpy(e.bs, live->e[i].bs, 12);
                    e.seen = true;
                }
        return &e;
    };
    for (int c = 0; c < NF; ++c) {
        const float v = std::min(kFace[c].hi, std::max(kFace[c].lo, faceValue(c, sh.face[c])));
        for (int k = 0; k < 2; ++k) {
            if (!kFace[c].bone[k]) continue;
            FaceEnt* e = entry(kFace[c].bone[k]);
            if (!e || v == 0) continue;
            const int kind = kFace[c].kind;
            if (kind == F_ALL) {
                for (float& x : e->s) x *= 1.f + v;
            } else if (kind <= F_FWD) {  // scale along the bone axis closest to the head's side / up / forward
                float q[4];
                if (!worldRot(s.obj, e->bone, q)) continue;
                int best = 0;
                float bd = -1;
                for (int a = 0; a < 3; ++a) {
                    const float ax[3] = {a == 0 ? 1.f : 0.f, a == 1 ? 1.f : 0.f, a == 2 ? 1.f : 0.f};
                    float w[3];
                    qrot(q, ax, w);
                    const float d = std::fabs(w[0] * dir[kind][0] + w[1] * dir[kind][1] + w[2] * dir[kind][2]);
                    if (d > bd) bd = d, best = a;
                }
                e->s[best] *= 1.f + v;
            } else {  // move: the head's direction, turned into the parent bone's space
                float q[4];
                if (!worldRot(s.obj, parentOf(s, e->bone), q)) continue;
                const float* want = dir[kind == F_MBACK ? 2 : kind - F_MSIDE];
                const float sg = (kind == F_MSIDE && k == 1) || kind == F_MBACK ? -1.f : 1.f;
                const float wv[3] = {want[0] * v * sg, want[1] * v * sg, want[2] * v * sg};
                const float qc[4] = {-q[0], -q[1], -q[2], q[3]};
                float lv[3];
                qrot(qc, wv, lv);
                if (!std::isfinite(lv[0] + lv[1] + lv[2])) continue;
                for (int i = 0; i < 3; ++i) e->t[i] += lv[i];
            }
        }
    }
    g_face.live.store(S, std::memory_order_release);
    return true;
}

// ---- bounce -----------------------------------------------------------------------------------
struct BounceEnt { int slot = -1, pslot = -1, grp = 0, side = 0; float bt[3] = {}, lt[3] = {}, x[3] = {}, v[3] = {}; bool seen = false, init = false; };
struct BounceSet { uintptr_t skel = 0; int n = 0, slots = 0; float amt[2] = {}, k = 0, c = 0; int64_t last = 0; BounceEnt e[4]; };
Ring<BounceSet> g_bounce;
constexpr float kBounceMax = 0.05f;  // metres a bone may leave its place
// This pass's swing per spring (left / right breast, left / right butt), in object space: the clothes over them get the
// same push. Written by the bounce and read by the fit in the same pass, on the thread posing the player's skeleton.
// (Plain globals, not thread_local: larp redirects the game's thread-local storage.)
float g_swing[4][3];
std::atomic<uintptr_t> g_swingSkel{0};
void bouncePose(uintptr_t skel) {
    BounceSet* S = g_bounce.live.load(std::memory_order_acquire);
    if (g_swingSkel.load(std::memory_order_relaxed) == skel) g_swingSkel.store(0, std::memory_order_relaxed);
    if (!S || S->skel != skel) return;
    const uintptr_t buf = *reinterpret_cast<uintptr_t*>(skel);
    const int n = *reinterpret_cast<int32_t*>(skel + 0x1D8);
    if (!buf || n != S->slots) return;
    static double qpf = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (qpf == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        qpf = double(f.QuadPart);
    }
    double dt = S->last ? double(now.QuadPart - S->last) / qpf : 0;
    const bool fresh = dt <= 0 || dt > 0.25;    // first pass, or the game stood still (pause, loading): from rest
    const bool again = !fresh && dt < 0.002;    // a second pass in the same frame: no time passes
    if (!again) S->last = now.QuadPart;
    dt = again ? 0 : std::min(dt, 1.0 / 30);
    const auto upd = reinterpret_cast<UpdateFn>(g_base + kSkelUpdate);
    upd(skel);  // this pose's object-space transforms (the parents' places are read from them)
    bool wrote = false;
    memset(g_swing, 0, sizeof g_swing);
    for (int i = 0; i < S->n; ++i) {
        BounceEnt& e = S->e[i];
        if (e.slot < 0 || e.slot >= n || e.pslot < 0 || e.pslot >= n) continue;
        float* d = reinterpret_cast<float*>(buf + size_t(e.slot) * 48);
        const float* P = reinterpret_cast<const float*>(buf + size_t(n + 1 + e.pslot) * 48);
        if (!e.seen || d[4] != e.lt[0] || d[5] != e.lt[1] || d[6] != e.lt[2]) e.bt[0] = d[4], e.bt[1] = d[5], e.bt[2] = d[6];
        const float sv[3] = {e.bt[0] * P[8], e.bt[1] * P[9], e.bt[2] * P[10]};
        float r[3];
        qrot(P, sv, r);
        const float pt[3] = {P[4] + r[0], P[5] + r[1], P[6] + r[2]};  // where the animation puts it
        if (!std::isfinite(pt[0] + pt[1] + pt[2])) continue;
        const float dx = e.x[0] - pt[0], dy = e.x[1] - pt[1], dz = e.x[2] - pt[2];
        if (fresh || !e.init || dx * dx + dy * dy + dz * dz > 0.09f) {
            memcpy(e.x, pt, 12);
            e.v[0] = e.v[1] = e.v[2] = 0;
            e.init = true;
        }
        const int steps = again ? 0 : std::max(1, int(std::ceil(dt * 240.0)));
        const float h = steps ? float(dt / steps) : 0.f;
        for (int st = 0; st < steps; ++st)
            for (int a = 0; a < 3; ++a) {
                e.v[a] += (-S->k * (e.x[a] - pt[a]) - S->c * e.v[a]) * h;
                e.x[a] += e.v[a] * h;
            }
        float off[3] = {(e.x[0] - pt[0]) * S->amt[e.grp], (e.x[1] - pt[1]) * S->amt[e.grp], (e.x[2] - pt[2]) * S->amt[e.grp]};
        float len = vlen(off);
        if (!std::isfinite(len)) { e.init = false; continue; }
        if (len > kBounceMax) for (float& o : off) o *= kBounceMax / len;
        memcpy(g_swing[(e.grp * 2 + e.side) & 3], off, 12);
        const float qc[4] = {-P[0], -P[1], -P[2], P[3]};
        float lo[3];
        qrot(qc, off, lo);
        for (int a = 0; a < 3; ++a) lo[a] = std::fabs(P[8 + a]) > 1e-3f ? lo[a] / P[8 + a] : 0.f;
        const float nt[3] = {e.bt[0] + lo[0], e.bt[1] + lo[1], e.bt[2] + lo[2]};
        if (!std::isfinite(nt[0] + nt[1] + nt[2])) continue;
        d[4] = nt[0], d[5] = nt[1], d[6] = nt[2];
        memcpy(e.lt, nt, 12);
        e.seen = true;
        wrote = true;
    }
    g_swingSkel.store(skel, std::memory_order_relaxed);
    if (wrote) upd(skel);
}
bool bounceBind(uintptr_t ped, const Shape& sh) {
    if (!anyBounce(sh)) { g_bounce.live.store(nullptr, std::memory_order_release); return true; }
    Skel s;
    if (!openSkel(ped, s)) return false;
    BounceSet* live = g_bounce.live.load();
    BounceSet* S = g_bounce.fresh();
    S->skel = s.obj, S->slots = s.n;
    S->amt[0] = std::min(2.f, std::max(0.f, sh.bounce[0] / 100.f)), S->amt[1] = std::min(2.f, std::max(0.f, sh.bounce[1] / 100.f));
    const float hz = 6.0f - 3.5f * std::min(1.f, std::max(0.f, sh.bounce[2] / 100.f));      // softer: slower
    const float zeta = 0.45f - 0.37f * std::min(1.f, std::max(0.f, sh.bounce[3] / 100.f));  // settling: swings on
    const float w = 6.2831853f * hz;
    S->k = w * w, S->c = 2.f * zeta * w;
    for (int g = 0; g < 2; ++g)
        for (int k = 0; k < 2 && S->amt[g] > 0; ++k) {
            const int b = boneIndex(s.obj, kBounceBone[g][k]);
            const int sl = slotOf(s, b), ps = b >= 0 ? slotOf(s, parentOf(s, b)) : -1;
            if (sl < 0 || ps < 0) continue;
            BounceEnt& e = S->e[S->n++];
            e.slot = sl, e.pslot = ps, e.grp = g, e.side = k;
            if (live && live->skel == S->skel)  // the swing carries over
                for (int i = 0; i < live->n; ++i)
                    if (live->e[i].slot == sl) e = live->e[i], e.grp = g, e.side = k, e.pslot = ps;
        }
    g_bounce.live.store(S, std::memory_order_release);
    return true;
}

// ---- clothes fit ------------------------------------------------------------------------------
struct FitEnt { int slot = -1, grp = 0, pslot = -1, follow = -1; float fw = 0, bt[3] = {}, lt[3] = {}; bool seen = false; };
struct FitSet { uintptr_t skel = 0; int n = 0, slots = 0; float off[NFIT] = {}; FitEnt e[NFB]; float turn = 0; int arm[2] = {-1, -1}, fore[2] = {-1, -1}; };
// ---- 1.0.0: arms clear the hips (Arms Out, after Heavy Weight, sweetbellly, GPL-3.0-or-later) ----
// A hanging upper arm is turned away from the body in its clavicle's space (x out along the shoulders, z down on the left,
// up on the right, y forward), never closer than an angle that grows with the hips' weight. Bent, raised or reaching
// arms get less and then nothing, so hands that hold or touch something stay. A rotation of ours carries a mark in its
// floats' lowest bits, so a frame the game didn't pose anew isn't turned twice.
constexpr uint32_t kArmMark[3] = {0xA5, 0x5A, 0x3C};
constexpr float kDegR = 0.01745329252f, kArmHangs = 14.f, kArmGone = 134.f;
bool armMarked(const float* v) {
    uint32_t b[3];
    memcpy(b, v, 12);
    return (b[0] & 0xFF) == kArmMark[0] && (b[1] & 0xFF) == kArmMark[1] && (b[2] & 0xFF) == kArmMark[2];
}
float armFade(float v, float full, float none) {  // 1 up to full, 0 from none on
    const float t = std::min(1.f, std::max(0.f, (none - v) / (none - full)));
    return t * t * (3.f - 2.f * t);
}
bool unitQ(const float* q) {
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return n > 0.99f && n < 1.01f;
}
void rotQ(const float* q, const float* v, float* o) {  // v turned by q (x, y, z, w)
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float tx = 2.f * (y * v[2] - z * v[1]), ty = 2.f * (z * v[0] - x * v[2]), tz = 2.f * (x * v[1] - y * v[0]);
    o[0] = v[0] + w * tx + (y * tz - z * ty);
    o[1] = v[1] + w * ty + (z * tx - x * tz);
    o[2] = v[2] + w * tz + (x * ty - y * tx);
}
// q: the upper arm's rotation, f: the forearm's; side 1 left, -1 right; turn: radians. True: turned.
bool armTurnOut(float* q, const float* f, float side, float turn) {
    if (turn <= 0 || !unitQ(q) || !unitQ(f) || armMarked(q)) return false;
    const float ex[3] = {1.f, 0.f, 0.f};
    float d[3];
    rotQ(q, ex, d);
    const float down = side * d[2];
    if (!(down > 0.05f)) return false;
    const float out = std::atan2(d[0], down) / kDegR, fwd = std::asin(std::min(1.f, std::fabs(d[1]))) / kDegR;
    const float bend = 2.f * std::acos(std::min(1.f, std::fabs(f[3]))) / kDegR;
    const bool ahead = d[1] > 0;
    const float w = (ahead ? armFade(fwd, 20.f, 55.f) : armFade(fwd, 35.f, 75.f)) * armFade(bend, 45.f, 100.f);
    const float fades = (1.f - w) * kArmGone;
    const float to = w > 0 ? out + std::max(0.f, kArmHangs + turn / kDegR - fades - out) : out;
    if (!(out < to - 0.01f)) return false;
    const float h = 0.5f * side * std::min(to - out, 60.f) * kDegR, sn = std::sin(h), cs = std::cos(h);
    const float r[4] = {cs * q[0] + sn * q[2], cs * q[1] + sn * q[3], cs * q[2] - sn * q[0], cs * q[3] - sn * q[1]};  // (0, sn, 0, cs) * q
    memcpy(q, r, 16);
    uint32_t b[3];
    memcpy(b, q, 12);
    for (int a = 0; a < 3; ++a) b[a] = (b[a] & ~0xFFu) | kArmMark[a];
    memcpy(q, b, 12);
    return true;
}
Ring<FitSet> g_fit;
// Which bounce spring a garment bone lies over (0/1 breasts, 2/3 butt; -1 none), and how much of its swing it takes.
int followOf(const char* name, float& w) {
    const std::string s = name;
    auto has = [&](const char* k) { return s.find(k) != std::string::npos; };
    w = 1.f;
    if (has("gm_bra_l_")) return 0;
    if (has("gm_bra_r_")) return 1;
    if (has("thighbutt")) return has("_l_thighbutt") ? 2 : 3;
    w = 0.6f;
    if (has("spine4_lf") || has("spine5_lf")) return 0;
    if (has("spine4_rf") || has("spine5_rf")) return 1;
    if (has("pelvis_lb") || has("gm_u01_l_thigh01_cb") || has("gm_l01_l_thigh01_cb")) return 2;
    if (has("pelvis_rb") || has("gm_u01_r_thigh01_cb") || has("gm_l01_r_thigh01_cb")) return 3;
    return -1;
}
void fitPose(uintptr_t skel) {
    FitSet* S = g_fit.live.load(std::memory_order_acquire);
    if (!S || S->skel != skel) return;
    const uintptr_t buf = *reinterpret_cast<uintptr_t*>(skel);
    const int n = *reinterpret_cast<int32_t*>(skel + 0x1D8);
    if (!buf || n != S->slots) return;
    const bool swing = g_swingSkel.load(std::memory_order_relaxed) == skel;  // g_swing is of this pass
    bool wrote = false;
    if (S->turn > 0)
        for (int k = 0; k < 2; ++k)
            if (S->arm[k] >= 0 && S->arm[k] < n && S->fore[k] >= 0 && S->fore[k] < n)
                wrote |= armTurnOut(reinterpret_cast<float*>(buf + size_t(S->arm[k]) * 48), reinterpret_cast<const float*>(buf + size_t(S->fore[k]) * 48),
                                    k == 0 ? 1.f : -1.f, S->turn);
    for (int i = 0; i < S->n; ++i) {
        FitEnt& e = S->e[i];
        if (e.slot < 0 || e.slot >= n) continue;
        float jl[3] = {0, 0, 0};  // the swing of the body under this bone, in its parent's space
        if (swing && e.follow >= 0 && e.pslot >= 0 && e.pslot < n) {
            const float* P = reinterpret_cast<const float*>(buf + size_t(n + 1 + e.pslot) * 48);
            const float qc[4] = {-P[0], -P[1], -P[2], P[3]};
            const float wo[3] = {g_swing[e.follow][0] * e.fw, g_swing[e.follow][1] * e.fw, g_swing[e.follow][2] * e.fw};
            qrot(qc, wo, jl);
            for (int a = 0; a < 3; ++a) jl[a] = std::fabs(P[8 + a]) > 1e-3f ? jl[a] / P[8 + a] : 0.f;
            if (!std::isfinite(jl[0] + jl[1] + jl[2])) jl[0] = jl[1] = jl[2] = 0;
        }
        float* d = reinterpret_cast<float*>(buf + size_t(e.slot) * 48);
        if (!e.seen || d[4] != e.lt[0] || d[5] != e.lt[1] || d[6] != e.lt[2]) e.bt[0] = d[4], e.bt[1] = d[5], e.bt[2] = d[6];
        if (e.grp >= kFitAxial) {  // longer along its own line; the arm length is shared by upper arm and forearm
            const float al = vlen(e.bt);
            const float ao = std::max(0.f, S->off[e.grp]) * (e.grp == 7 ? 0.5f : 1.f);
            if (!std::isfinite(al) || al < 0.01f) continue;
            const float k = 1.f + ao / al;
            const float at[3] = {e.bt[0] * k, e.bt[1] * k, e.bt[2] * k};
            d[4] = at[0], d[5] = at[1], d[6] = at[2];
            memcpy(e.lt, at, 12);
            e.seen = wrote = true;
            continue;
        }
        // outward: away from the body bone's own line (its x axis runs along the bone)
        const float len = std::sqrt(e.bt[1] * e.bt[1] + e.bt[2] * e.bt[2]);
        if (!std::isfinite(len)) continue;
        float o = len < 0.01f ? 0.f : S->off[e.grp];
        if (o < -len * 0.8f) o = -len * 0.8f;  // never through the bone
        const float ul = len < 0.01f ? 1.f : len;
        const float nt[3] = {e.bt[0] + jl[0], e.bt[1] + e.bt[1] / ul * o + jl[1], e.bt[2] + e.bt[2] / ul * o + jl[2]};
        d[4] = nt[0], d[5] = nt[1], d[6] = nt[2];
        memcpy(e.lt, nt, 12);
        e.seen = wrote = true;
    }
    if (wrote) reinterpret_cast<UpdateFn>(g_base + kSkelUpdate)(skel);
}
bool fitBind(uintptr_t ped, const Shape& sh) {
    if (!anyFit(sh) && !anyBounce(sh) && sh.armsOut <= 0.1f) { g_fit.live.store(nullptr, std::memory_order_release); return true; }
    Skel s;
    if (!openSkel(ped, s)) return false;
    FitSet* live = g_fit.live.load();
    FitSet* S = g_fit.fresh();
    S->skel = s.obj, S->slots = s.n;
    for (int c = 0; c < NFIT; ++c) S->off[c] = std::min(kFitHi, std::max(kFit[c].lo, sh.fit[c])) * 0.01f;
    S->turn = sh.armsOut > 0.1f ? sh.armsOut * kDegR : 0.f;
    if (S->turn > 0) {
        S->arm[0] = slotOf(s, boneIndex(s.obj, "skel_l_upperarm")), S->arm[1] = slotOf(s, boneIndex(s.obj, "skel_r_upperarm"));
        S->fore[0] = slotOf(s, boneIndex(s.obj, "skel_l_forearm")), S->fore[1] = slotOf(s, boneIndex(s.obj, "skel_r_forearm"));
    }
    for (const FitBone& b : kFitBones) {
        float fw = 0;
        int follow = followOf(b.name, fw);
        if (follow >= 0 && sh.bounce[follow / 2] <= 0) follow = -1;
        if (S->off[b.grp] == 0 && follow < 0) continue;
        const int bi = boneIndex(s.obj, b.name), slot = slotOf(s, bi);
        if (slot < 0) continue;
        int pslot = -1;
        if (follow >= 0 && (pslot = slotOf(s, parentOf(s, bi))) < 0) follow = -1;
        if (S->off[b.grp] == 0 && follow < 0) continue;
        FitEnt& e = S->e[S->n++];
        if (live && live->skel == S->skel)
            for (int i = 0; i < live->n; ++i)
                if (live->e[i].slot == slot) e = live->e[i];
        e.slot = slot, e.grp = b.grp, e.pslot = pslot, e.follow = follow, e.fw = fw;
    }
    g_fit.live.store(S, std::memory_order_release);
    return true;
}

// ---- standing height ----------------------------------------------------------------------------
// The game holds the hips at the rig's own height whatever size the body has, so a bigger body stands on bent knees.
// The root is lifted by the share its legs are longer by, the legs are straightened so the feet stay where they were,
// and the lift goes into the frame the skeleton was posed from and its copies (hair, lashes and cloth are worked out
// from those).
std::atomic<uintptr_t> g_hlSkel{0};
std::atomic<int> g_hlSlot{-1};
std::atomic<float> g_hlOff{0};       // share of the hip height to lift by; 0 = off
int g_hlLeg[2][3] = {{-1, -1, -1}, {-1, -1, -1}};  // thigh, calf, foot slots (written before g_hlSkel)
float g_hlLast[3] = {};
bool g_hlSeen = false;
std::atomic<uintptr_t> g_hlOwner{0}, g_hlMap{0};
std::atomic<float> g_hlNow{0};       // the lift of the last pass (metres)
uintptr_t g_hlWork[32] = {};         // working frames: the ones the skeleton was posed from
std::atomic<int> g_hlWorkN{0};
std::atomic<uintptr_t> g_hlState{0};
constexpr float kHlRate = 0.003f;    // metres the lift may change per pass
struct HlFr { uintptr_t f; float z, lift; };
HlFr g_hlFr[16] = {};
int g_hlFrNext = 0;
std::atomic_flag g_hlLock = ATOMIC_FLAG_INIT;
struct HlLock {
    HlLock() { while (g_hlLock.test_and_set(std::memory_order_acquire)) _mm_pause(); }
    ~HlLock() { g_hlLock.clear(std::memory_order_release); }
};
inline bool hlIsWork(uintptr_t f) {
    const int n = std::min(g_hlWorkN.load(std::memory_order_acquire), 32);
    for (int i = 0; i < n; ++i)
        if (g_hlWork[i] == f) return true;
    return false;
}
inline void hlNoteWork(uintptr_t f) {
    if (hlIsWork(f)) return;
    const int n = g_hlWorkN.load(std::memory_order_relaxed);
    if (n < 32) {
        g_hlWork[n] = f;
        g_hlWorkN.store(n + 1, std::memory_order_release);
    }
}
inline float hlFrGet(uintptr_t f, float z) {  // lock held: the lift a frame holds (0: none, or its height isn't ours)
    for (const HlFr& e : g_hlFr)
        if (e.f == f) return memcmp(&e.z, &z, 4) == 0 ? e.lift : 0.f;
    return 0;
}
inline void hlFrSet(uintptr_t f, float z, float lift) {
    for (HlFr& e : g_hlFr)
        if (e.f == f) { e.z = z, e.lift = lift; return; }
    g_hlFr[g_hlFrNext] = {f, z, lift};
    g_hlFrNext = (g_hlFrNext + 1) % 16;
}
inline float* hlFrameZ(uintptr_t frame, uintptr_t map, size_t lim) {  // the root's height in a frame, or null
    if (frame < 0x10000 || map < 0x10000 || (frame & 3)) return nullptr;
    const uint16_t ix = *reinterpret_cast<const uint16_t*>(map);
    if (ix == 0xFFFF || (lim && size_t(ix & 0x7FFF) * 4 + 12 > lim)) return nullptr;
    return reinterpret_cast<float*>(frame + size_t(ix & 0x7FFF) * 4) + 2;
}
// The frame this skeleton was posed from: the pose job holds it in rsi and the bone -> frame map in rdi across the call
// at 0x048AB43B; they're read back by unwinding out of the stub. Nothing unless the caller is exactly that call.
bool hlJobFrame(uintptr_t skel, uintptr_t& frame, uintptr_t& map) {
    const Hook* h = g_sites[H_POSE].h;
    if (!h) return false;
    const uintptr_t ret = g_base + kPoseJobRet;
    const uintptr_t s0 = reinterpret_cast<uintptr_t>(h->stub), s1 = s0 + sizeof h->stub;
    CONTEXT c;
    RtlCaptureContext(&c);
    for (int i = 0; i < 10; ++i) {
        const bool inStub = c.Rip >= s0 && c.Rip < s1;
        DWORD64 base = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
        if (!rf) return false;
        void* hd = nullptr;
        DWORD64 ef = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, rf, &c, &hd, &ef, nullptr);
        if (inStub) {
            if (c.Rip != ret || c.Rbx != skel) return false;
            frame = uintptr_t(c.Rsi);
            map = uintptr_t(c.Rdi);
            return frame > 0x10000 && map > 0x10000 && (frame & 15) == 0;
        }
    }
    return false;
}
// After the game's pose job: which character's jobs are the player's.
void hlPoseJob(uintptr_t job) {
    if (g_hlOff.load(std::memory_order_relaxed) == 0) return;
    const uintptr_t skel = *reinterpret_cast<const uintptr_t*>(job + 0x30);
    if (!skel || skel != g_hlSkel.load(std::memory_order_acquire)) return;
    g_hlMap.store(*reinterpret_cast<const uintptr_t*>(job + 0x38), std::memory_order_relaxed);
    g_hlOwner.store(*reinterpret_cast<const uintptr_t*>(job + 0x40), std::memory_order_relaxed);
}
// After one of the game's frame copies: a copy of the player's frame carries the lift (the input the movement works
// from never does: lifting that sank the body into the ground).
void hlCopyJob(uintptr_t job) {
    if (g_hlOff.load(std::memory_order_relaxed) == 0) return;
    const uintptr_t owner = *reinterpret_cast<const uintptr_t*>(job + 0x58);
    if (owner < 0x10000 || owner != g_hlOwner.load(std::memory_order_relaxed)) return;
    if (!*reinterpret_cast<const uint8_t*>(job + 0x40)) return;  // another layout: not a plain copy
    const uintptr_t to = *reinterpret_cast<const uintptr_t*>(job + 0x28), from = *reinterpret_cast<const uintptr_t*>(job + 0x30);
    const uintptr_t map = g_hlMap.load(std::memory_order_relaxed);
    const size_t lim = *reinterpret_cast<const uint32_t*>(job + 0x50);
    float* zt = hlFrameZ(to, map, lim);
    const float* zf = hlFrameZ(from, map, lim);
    if (!zt || !zf || lim < 16) return;
    const float lift = g_hlNow.load(std::memory_order_relaxed);
    const float vt = *zt, vf = *zf;
    int role = 1;  // 1 output, 2 stored state, 3 input
    if (hlIsWork(to)) {
        role = 3;
        g_hlState.store(from, std::memory_order_relaxed);
    } else if (to == g_hlState.load(std::memory_order_relaxed))
        role = 2;
    if (role == 3) {  // the input never carries a lift: when the stored state still holds ours, it comes out
        float had = 0;
        if (memcmp(&vt, &vf, 4) == 0) {
            HlLock lk;
            had = hlFrGet(from, vf);
        }
        if (had > 0) *zt = vt - had;
        return;
    }
    if (!hlIsWork(from)) return;
    HlLock lk;
    const float had = memcmp(&vt, &vf, 4) == 0 ? hlFrGet(from, vf) : 0.f;
    if (had > 0)
        hlFrSet(to, vt, had);  // a copy of a frame that is lifted already
    else if (lift >= 0.002f && lift <= 0.5f && std::isfinite(vt)) {
        *zt = vt + lift;
        hlFrSet(to, vt + lift, lift);
    } else
        hlFrSet(to, vt, 0);
}
void hipPose(uintptr_t skel) {
    const float off = g_hlOff.load(std::memory_order_relaxed);
    const int slot = g_hlSlot.load(std::memory_order_relaxed);
    if (off == 0 || slot < 0 || skel != g_hlSkel.load(std::memory_order_acquire)) return;
    float liftOut = 0;
    struct Out { float& v; ~Out() { g_hlNow.store(v, std::memory_order_relaxed); } } out{liftOut};  // the copies of the next pass get this pass's lift
    const uintptr_t buf = *reinterpret_cast<uintptr_t*>(skel);
    const int n = *reinterpret_cast<int32_t*>(skel + 0x1D8);
    if (!buf || slot >= n) return;
    for (auto& lg : g_hlLeg)
        for (int sl : lg)
            if (sl < 0 || sl >= n) return;
    const auto L = [&](int sl) { return reinterpret_cast<float*>(buf + size_t(sl) * 48); };
    const auto G = [&](int sl) { return reinterpret_cast<float*>(buf + size_t(n + 1 + sl) * 48); };
    const auto upd = reinterpret_cast<UpdateFn>(g_base + kSkelUpdate);
    float* d = L(slot);
    uintptr_t frame = 0, fmap = 0;
    float* fz = nullptr;
    float pre = 0;
    if (hlJobFrame(skel, frame, fmap)) fz = hlFrameZ(frame, fmap, 0);
    if (fz) {
        hlNoteWork(frame);
        const float v = *fz;
        {
            HlLock lk;
            pre = hlFrGet(frame, v);
        }
        if (!(pre > 0 && std::fabs(d[6] - v) < 1e-4f)) pre = 0;
    } else if (g_hlSeen && d[4] == g_hlLast[0] && d[5] == g_hlLast[1] && d[6] == g_hlLast[2]) {
        liftOut = g_hlNow.load(std::memory_order_relaxed);
        return;  // still our own pose: the game hasn't written a new one
    }
    if (pre > 0) {  // posed from a frame we lifted already: out first
        d[6] -= pre;
        upd(skel);
    }
    const float base[3] = {d[4], d[5], d[6]};
    // before: where the feet are (they stay there), and how high the hips stand over the lower foot
    float F[2][3], Qf[2][4], T0[2][3];
    for (int k = 0; k < 2; ++k) {
        memcpy(F[k], G(g_hlLeg[k][2]) + 4, 12);
        memcpy(Qf[k], G(g_hlLeg[k][2]), 16);
        memcpy(T0[k], G(g_hlLeg[k][0]) + 4, 12);
    }
    const float hip = std::min(T0[0][2], T0[1][2]) - std::min(F[0][2], F[1][2]);
    // only a body standing on its legs is lifted (seated, in a car, lying or swimming the hips are where they belong),
    // and never further than both legs reach
    float cap = 1e9f, legs = 0;
    for (int k = 0; k < 2; ++k) {
        const float* K = G(g_hlLeg[k][1]) + 4;
        const float a[3] = {K[0] - T0[k][0], K[1] - T0[k][1], K[2] - T0[k][2]}, b[3] = {F[k][0] - K[0], F[k][1] - K[1], F[k][2] - K[2]};
        const float reach = (vlen(a) + vlen(b)) * 0.995f;
        const float dx = F[k][0] - T0[k][0], dy = F[k][1] - T0[k][1], dz = T0[k][2] - F[k][2];
        const float room = reach * reach - dx * dx - dy * dy;
        cap = std::min(cap, room > 0 ? std::sqrt(room) - dz : 0.f);
        legs = std::max(legs, reach);
    }
    if (!(legs > 0.05f)) return;
    const float up = std::min(1.f, std::max(0.f, (hip * (1.f + off) / legs - 0.62f) / 0.14f));  // 0 seated .. 1 standing
    float lift = std::min(off * hip * up * up * (3 - 2 * up), cap);
    const float prev = g_hlNow.load(std::memory_order_relaxed);
    if (std::isfinite(lift)) lift = prev + std::min(kHlRate, std::max(-kHlRate, lift - prev));  // no judder within a stride
    if (!std::isfinite(lift) || lift < 0.002f || lift > 0.5f) {
        g_hlSeen = false;
        return;
    }
    d[6] = base[2] + lift;
    if (fz && std::fabs(*fz - (base[2] + pre)) < 1e-4f) {
        *fz = d[6];
        HlLock lk;
        hlFrSet(frame, d[6], lift);
    }
    liftOut = lift;
    g_hlLast[0] = d[4], g_hlLast[1] = d[5], g_hlLast[2] = d[6];
    g_hlSeen = true;
    upd(skel);
    // the legs: two-bone reach back to where each foot was
    for (int k = 0; k < 2; ++k) {
        const int st = g_hlLeg[k][0], sc = g_hlLeg[k][1], sf = g_hlLeg[k][2];
        float T[3], K[3], E[3], Qt[4], Qc[4];
        memcpy(T, G(st) + 4, 12), memcpy(K, G(sc) + 4, 12), memcpy(E, G(sf) + 4, 12);
        memcpy(Qt, G(st), 16), memcpy(Qc, G(sc), 16);
        const float a[3] = {K[0] - T[0], K[1] - T[1], K[2] - T[2]}, b[3] = {E[0] - K[0], E[1] - K[1], E[2] - K[2]};
        const float tf[3] = {F[k][0] - T[0], F[k][1] - T[1], F[k][2] - T[2]};
        const float l1 = vlen(a), l2 = vlen(b);
        float dist = vlen(tf);
        if (l1 < 1e-3f || l2 < 1e-3f || dist < 1e-3f) continue;
        const float reach = (l1 + l2) * 0.998f;
        const float dir[3] = {tf[0] / dist, tf[1] / dist, tf[2] / dist};
        if (dist > reach) dist = reach;
        const float ad = a[0] * dir[0] + a[1] * dir[1] + a[2] * dir[2];
        float pole[3] = {a[0] - dir[0] * ad, a[1] - dir[1] * ad, a[2] - dir[2] * ad};  // the knee stays on its side
        float pl = vlen(pole);
        if (pl < 1e-4f) {
            const float bd = b[0] * dir[0] + b[1] * dir[1] + b[2] * dir[2];
            pole[0] = -(b[0] - dir[0] * bd), pole[1] = -(b[1] - dir[1] * bd), pole[2] = -(b[2] - dir[2] * bd);
            pl = vlen(pole);
            if (pl < 1e-5f) continue;
        }
        const float x = (l1 * l1 - l2 * l2 + dist * dist) / (2 * dist);
        const float y = std::sqrt(std::max(0.f, l1 * l1 - x * x));
        const float nk[3] = {dir[0] * x + pole[0] / pl * y, dir[1] * x + pole[1] / pl * y, dir[2] * x + pole[2] / pl * y};
        const float nf[3] = {dir[0] * dist - nk[0], dir[1] * dist - nk[1], dir[2] * dist - nk[2]};
        float r1[4], r2[4], b1[3], nQt[4], nQc[4], t[4];
        arc(a, nk, r1);
        qrot(r1, b, b1);
        arc(b1, nf, r2);
        qmul(r1, Qt, nQt);
        qmul(r1, Qc, t);
        qmul(r2, t, nQc);
        float* lt = L(st);
        float* lc = L(sc);
        float* lf = L(sf);
        float qp[4], inv[4], o[4];
        const float ltc[4] = {-lt[0], -lt[1], -lt[2], lt[3]};
        qmul(Qt, ltc, qp);  // the thigh's parent, in object space
        inv[0] = -qp[0], inv[1] = -qp[1], inv[2] = -qp[2], inv[3] = qp[3];
        qmul(inv, nQt, o);
        if (!std::isfinite(o[0] + o[1] + o[2] + o[3])) continue;
        float oc[4], of[4];
        inv[0] = -nQt[0], inv[1] = -nQt[1], inv[2] = -nQt[2], inv[3] = nQt[3];
        qmul(inv, nQc, oc);
        inv[0] = -nQc[0], inv[1] = -nQc[1], inv[2] = -nQc[2], inv[3] = nQc[3];
        qmul(inv, Qf[k], of);
        if (!std::isfinite(oc[0] + oc[1] + oc[2] + oc[3] + of[0] + of[1] + of[2] + of[3])) continue;
        memcpy(lt, o, 16), memcpy(lc, oc, 16), memcpy(lf, of, 16);
    }
    upd(skel);
}
// "" or why not.
std::string hipBind(uintptr_t ped, float off) {
    if (off == 0) {
        g_hlOff.store(0);
        return "";
    }
    Skel s;
    if (!openSkel(ped, s)) return "no skeleton";
    const int slot = slotOf(s, boneIndex(s.obj, "skel_root"));
    const char* names[2][3] = {{"skel_l_thigh", "skel_l_calf", "skel_l_foot"}, {"skel_r_thigh", "skel_r_calf", "skel_r_foot"}};
    int leg[2][3];
    for (int k = 0; k < 2; ++k)
        for (int j = 0; j < 3; ++j)
            if ((leg[k][j] = slotOf(s, boneIndex(s.obj, names[k][j]))) < 0) return std::string("no bone ") + names[k][j];
    if (slot < 0) return "no root bone";
    if (g_hlSkel.load() != s.obj || g_hlSlot.load() != slot) {
        g_hlOff.store(0);
        g_hlSkel.store(0);
        g_hlOwner.store(0);
        g_hlState.store(0);
        g_hlWorkN.store(0);
        g_hlSeen = false;
        memcpy(g_hlLeg, leg, sizeof leg);
        g_hlSlot.store(slot);
        g_hlSkel.store(s.obj, std::memory_order_release);
    }
    g_hlOff.store(std::min(0.45f, std::max(0.f, off)));
    return "";
}

// ---- the callbacks the stubs call --------------------------------------------------------------
std::atomic<int> g_poseFault{0};  // 1: a fault inside the pose callback switched the pose features off
void poseCallback(uintptr_t skel) {
    __try {
        hipPose(skel);
        facePose(skel);
        bouncePose(skel);
        fitPose(skel);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_face.live.store(nullptr);
        g_bounce.live.store(nullptr);
        g_fit.live.store(nullptr);
        g_hlOff.store(0);
        g_poseFault.store(1);
    }
}
void copyJobCallback(uintptr_t job) {
    __try {
        hlCopyJob(job);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_hlOff.store(0);
        g_poseFault.store(1);
    }
}
void poseJobCallback(uintptr_t job) {
    __try {
        hlPoseJob(job);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_hlOff.store(0);
        g_poseFault.store(1);
    }
}
#endif  // _WIN32 && _MSC_VER
std::string pauseText() {
#if defined(_WIN32) && defined(_MSC_VER)
    return pauseTextImpl();
#else
    return g_lg.pauseOn ? "Open the pause menu to see it" : "Off";
#endif
}

// ============================================================================================
//  Applying: UI fiber, every frame
// ============================================================================================
uintptr_t g_ped = 0;            // the ped the values were last written to
int g_pedWho = -1;
std::map<uint32_t, float> g_written;  // body controls we wrote, and what
std::map<uint32_t, std::pair<int, double>> g_fights;
std::set<uint32_t> g_letGo;
bool g_sizeWritten = false;
bool g_poseOk = false;          // the pose hook is in place and the callbacks attached
int g_poseTries = 0;
double g_poseRetryAt = 0;
bool g_hipJobs = false;         // the two job hooks for standing height
double g_nextBind = 0;
uintptr_t g_boundSkel = 0;
int g_boundSlots = 0;
bool g_said = false;
bool g_baseRead = false;        // this character's own body was read on this ped

// The values each control should have for this character: base + the slider (more / less), clamped.
void wanted(const Shape& sh, const std::vector<std::pair<uint32_t, bool>>& present, std::map<uint32_t, float>& out) {
    out.clear();
    auto has = [&](uint32_t id) {
        for (auto& p : present) if (p.first == id) return true;
        return false;
    };
    auto baseOf = [&](uint32_t id) { auto it = sh.base.find(id); return it != sh.base.end() ? it->second : 0.f; };
    for (int i = 0; i < NC; ++i) {
        const Control& c = kControls[i];
        if (!has(c.more) || sh.body[i] == 0) continue;
        const float s = sh.body[i] / 100.f;
        const bool pair = c.less && has(c.less);
        out[c.more] = std::min(kCtlMax, std::max(kCtlMin, baseOf(c.more) + (pair ? std::max(s, 0.f) : s)));
        if (pair) out[c.less] = std::min(kCtlMax, std::max(kCtlMin, baseOf(c.less) + std::max(-s, 0.f)));
    }
}

#if defined(_WIN32) && defined(_MSC_VER)
std::vector<Dof> g_dofs;
uint64_t pedObject() { return metaped::pedObject(game::me()); }

// The character played now (JASON, LUCIA), or -1 for anyone else (a model from Peds, no ped).
// Which story character a ped is. VI_GET_PERSCHAR_CHARACTER_HASH answers 0 for the live ped in most of the game (it
// wants the persistent record), so, as game.cpp does, Jason's and Lucia's records are also asked which ped is theirs.
int whoOf(const Ped& p) {
    const uint32_t ch = uint32_t(PERSCHAR::VI_GET_PERSCHAR_CHARACTER_HASH(p));
    if (ch == kJasonHash) return JASON;
    if (ch == kLuciaHash) return LUCIA;
    for (int w : {JASON, LUCIA}) {
        const Entity pc = PERSCHAR::_CREATE_PERSISTENT_CHARACTER(w == JASON ? kJasonHash : kLuciaHash);
        if (pc.valid() && PERSCHAR::_GET_PERSCHAR_PED_INDEX(pc) == p) return w;
    }
    return -1;
}
// The answer is kept for the same ped (a switch between Jason and Lucia is another ped) and asked again every 2 s.
Ped g_whoPed;
int g_whoCached = -1;
uint64_t g_whoAt = 0;
int playedWho() {
    if (game::transformed()) return -1;
    const Ped me = game::me();
    if (!game::exists(me)) return -1;
    const uint64_t t = GetTickCount64();
    if (me == g_whoPed && t - g_whoAt < 2000) return g_whoCached;
    const int who = whoOf(me);
    if (who != g_whoCached || me != g_whoPed)
        util::log("bodyshape: the ped played is %s", who == JASON ? "Jason" : who == LUCIA ? "Lucia" : "not Jason or Lucia");
    g_whoPed = me, g_whoCached = who, g_whoAt = t;
    return who;
}

bool ours(uint32_t id) {
    for (const Control& c : kControls)
        if (c.more == id || (c.less && c.less == id)) return true;
    return false;
}
void readBase(uintptr_t store, Shape& sh, int who) {
    dofsOf(store, g_dofs);
    int added = 0;
    for (const Dof& d : g_dofs)
        if (d.has && ours(d.id) && !sh.base.count(d.id)) {
            sh.base[d.id] = std::min(kCtlMax, std::max(kCtlMin, d.value));
            ++added;
        }
    if (added) {
        util::log("bodyshape: %s's own body read: %d control values kept as the base", whoName(who), added);
        touch();
    }
}

// Every frame while there's something to hold: the body controls, put back when the game resets them.
void applyBody(uintptr_t ped, const Shape& sh, double now) {
    const uintptr_t store = storeOf(ped);
    if (!store) return;
    dofsOf(store, g_dofs);
    std::vector<std::pair<uint32_t, bool>> present;
    present.reserve(g_dofs.size());
    for (const Dof& d : g_dofs) present.emplace_back(d.id, d.has);
    std::map<uint32_t, float> want;
    wanted(sh, present, want);
    // a control we wrote that is back at its start: the character's own value goes back once, then it's the game's
    for (auto it = g_written.begin(); it != g_written.end();) {
        if (want.count(it->first)) { ++it; continue; }
        auto b = sh.base.find(it->first);
        if (b != sh.base.end()) guardedSet(store, it->first, b->second);
        it = g_written.erase(it);
    }
    for (const auto& w : want) {
        if (g_letGo.count(w.first)) continue;
        const Dof* d = nullptr;
        for (const Dof& x : g_dofs) if (x.id == w.first) { d = &x; break; }
        if (!d) continue;
        if (d->has && std::fabs(d->value - w.second) <= 1e-4f) continue;
        // a control the game sets back again and again is one its animation drives: holding it makes the body twitch
        auto& f = g_fights[w.first];
        if (now - f.second > 3.0) f = {0, now};
        if (++f.first > 45) {
            g_letGo.insert(w.first);
            util::log("bodyshape: the game keeps setting control %08X back (%d times in %.1f s): left to the game", w.first, f.first, now - f.second);
            continue;
        }
        if (guardedSet(store, w.first, w.second)) g_written[w.first] = w.second;
    }
}

// ---- 1.0.0: every copy of Jason and Lucia (the companion, the wardrobe's preview, the pause menu's) ----
// After Heavy Weight (sweetbellly, GPL-3.0-or-later): the ped pool (game+0ABB6918: +0 the array, +8 the element size)
// is looked through once a second; a ped with Jason's or Lucia's model record (CPed +0x20) is that character, whatever
// body the game gave it. Each copy gets its character's body controls every frame (size and pose stay the game's).
constexpr uint32_t kPedPoolRva = 0x0ABB6918;
struct Copy { uintptr_t ped = 0, model = 0; int who = -1; std::map<uint32_t, float> written; };
std::vector<Copy> g_copies;
uintptr_t g_model[2] = {};
uintptr_t modelRecord(uintptr_t ped) {
    uintptr_t m = 0;
    return ped && rd(ped + 0x20, m) && m > 0x10000 ? m : 0;
}
void learnModel(int w, double now) {
    static double at[2] = {};
    if (g_model[w] || now < at[w]) return;
    at[w] = now + 2.0;
    const Entity pc = PERSCHAR::_CREATE_PERSISTENT_CHARACTER(w == JASON ? 0x072B3FF4u : 0xD058819Fu);
    if (!pc.valid()) return;
    const Ped p = PERSCHAR::_GET_PERSCHAR_PED_INDEX(pc);
    if (!p.valid() || !ENTITY::DOES_ENTITY_EXIST(p)) return;
    g_model[w] = modelRecord(uintptr_t(metaped::pedObject(p)));
    if (g_model[w]) util::log("bodyshape: %s's model record %llX", whoName(w), (unsigned long long)g_model[w]);
}
void copiesScan(uintptr_t played, int playedWho, double now) {
    static double at = 0;
    if (now < at) return;
    at = now + 1.0;
    if (playedWho >= 0 && !g_model[playedWho]) g_model[playedWho] = modelRecord(played);
    learnModel(JASON, now);
    learnModel(LUCIA, now);
    uintptr_t vt = 0, pool = 0, arr = 0;
    uint32_t stride = 0;
    if (!rd(played, vt) || !rd(g_base + kPedPoolRva, pool) || !rd(pool, arr) || !rd(pool + 8, stride) || stride < 0x100 || stride > 0x10000) return;
    for (auto it = g_copies.begin(); it != g_copies.end();) {  // gone, or another ped in its place
        uintptr_t v = 0;
        if (!rd(it->ped, v) || v != vt || modelRecord(it->ped) != it->model || it->ped == played) it = g_copies.erase(it);
        else ++it;
    }
    for (int i = 0; i < 4096; ++i) {
        const uintptr_t obj = arr + uintptr_t(i) * stride;
        uintptr_t v = 0;
        if (!rd(obj, v)) break;
        if (v != vt || obj == played) continue;
        const uintptr_t m = modelRecord(obj);
        int w = -1;
        for (int k = 0; k < 2; ++k) if (m && m == g_model[k]) w = k;
        if (w < 0) continue;
        bool known = false;
        for (const Copy& c : g_copies) known = known || c.ped == obj;
        if (known || g_copies.size() >= 16) continue;
        Copy c;
        c.ped = obj, c.model = m, c.who = w;
        g_copies.push_back(c);
        util::log("bodyshape: a copy of %s: ped %llX (pool slot %d)", whoName(w), (unsigned long long)obj, i);
    }
}
void copiesApply() {
    std::vector<Dof> dofs;
    for (Copy& c : g_copies) {
        Shape& sh = g_s[c.who];
        const uintptr_t store = storeOf(c.ped);
        if (!store) continue;
        if (sh.base.empty()) readBase(store, sh, c.who);  // not played yet this time: the copy's body is the game's own
        if (!anyBody(sh) && c.written.empty()) continue;
        dofsOf(store, dofs);
        std::vector<std::pair<uint32_t, bool>> present;
        present.reserve(dofs.size());
        for (const Dof& d : dofs) present.emplace_back(d.id, d.has);
        std::map<uint32_t, float> want;
        if (anyBody(sh)) wanted(sh, present, want);
        for (auto it = c.written.begin(); it != c.written.end();) {
            if (want.count(it->first)) { ++it; continue; }
            auto b = sh.base.find(it->first);
            if (b != sh.base.end()) guardedSet(store, it->first, b->second);
            it = c.written.erase(it);
        }
        for (const auto& w : want) {
            const Dof* d = nullptr;
            for (const Dof& x : dofs) if (x.id == w.first) { d = &x; break; }
            if (!d || (d->has && std::fabs(d->value - w.second) <= 1e-4f)) continue;
            if (guardedSet(store, w.first, w.second)) c.written[w.first] = w.second;
        }
    }
}

// The pose features (face, bounce, fit, standing): bound again when a value changed, and once a second if the
// skeleton changed (a load, a model change, other clothes).
void applyPose(uintptr_t ped, const Shape& sh, double now, bool changed) {
    const float own = sh.own > 0 ? sh.own : 1.f;
    const float onPed = sizeNow(ped);
    const float hipShare = sh.stand && onPed > 0 ? std::max(0.f, onPed / own - 1.f) : 0.f;
    const bool need = anyFace(sh) || anyBounce(sh) || anyFit(sh) || sh.armsOut > 0.1f || hipShare >= 0.01f;
    if (!need) {
        if (g_face.live.load() || g_bounce.live.load() || g_fit.live.load() || g_hlOff.load() != 0) {
            g_face.live.store(nullptr);
            g_bounce.live.store(nullptr);
            g_fit.live.store(nullptr);
            g_hlOff.store(0);
        }
        return;
    }
    if (!g_poseWhy.empty() || g_poseFault.load()) return;
    if (!g_poseOk) {
        // a game thread can be inside the routine's first bytes at that moment: tried again a few times, 5 s apart
        if (now < g_poseRetryAt) return;
        const std::string why = installHook(H_POSE);
        if (!why.empty()) {
            if (++g_poseTries < 4 && why.find("stayed inside") != std::string::npos) {
                g_poseRetryAt = now + 5.0;
                util::log("bodyshape: pose hook not in place yet (%s): trying again in 5 s", why.c_str());
                return;
            }
            g_poseWhy = why;
            util::log("bodyshape: face, fit, bounce and standing can't run: %s", why.c_str());
            util::toast("Body Shape: face, fit and bounce aren't available: %s", i18n::tr(why).c_str());
            return;
        }
        attach(H_POSE, &poseCallback);
        g_poseOk = true;
    }
    if (hipShare >= 0.01f && !g_hipJobs) {
        g_hipJobs = true;  // tried once
        std::string why = installHook(H_COPY);
        if (why.empty()) why = installHook(H_POSEJOB);
        if (why.empty()) {
            attach(H_COPY, &copyJobCallback);
            attach(H_POSEJOB, &poseJobCallback);
        } else
            util::log("bodyshape: standing height: hair and lashes may not follow a taller body: %s", why.c_str());
    }
    bool again = changed;
    if (now >= g_nextBind) {
        g_nextBind = now + 1.0;
        Skel s;
        if (openSkel(ped, s) && (s.obj != g_boundSkel || s.n != g_boundSlots)) {
            g_boundSkel = s.obj, g_boundSlots = s.n;
            again = true;
        }
        if (std::fabs(g_hlOff.load() - std::min(0.45f, hipShare)) > 0.002f) again = true;
    }
    if (!again) return;
    // a drag moves a slider every frame: bind at most every 100 ms (the ring's set a pose thread still reads is safe)
    static double lastBind = -1;
    if (now - lastBind < 0.1) { g_bodyDirty = true; return; }
    lastBind = now;
    const bool face = faceBind(ped, sh), bounce = bounceBind(ped, sh), fit = fitBind(ped, sh);  // all three, whatever one says
    const bool ok = face && bounce && fit;
    hipBind(ped, hipShare >= 0.01f ? hipShare : 0.f);
    if (!ok && !g_said) {
        g_said = true;
        util::log("bodyshape: this body has no skeleton to shape yet (loading?): tried again in a second");
    }
}
#endif

}  // namespace

// ============================================================================================
//  Public
// ============================================================================================
bool supported(std::string* why) {
#if defined(_WIN32) && defined(_MSC_VER)
    const bool ok = check();
    if (!ok && why) *why = g_why;
    return ok;
#else
    if (g_simOn) return true;
    if (why) *why = "needs game build 1.0.2.1";
    return false;
#endif
}
void simSet(bool on, int who) {
    g_simOn = on;
    g_simWho = who == JASON ? JASON : LUCIA;
}

void tick(double now) {
    load();
    if (g_dirtySave && now >= g_saveAt) {
        g_dirtySave = false;
        save();
    }
#if defined(_WIN32) && defined(_MSC_VER)
    if (!check()) return;
    if (g_coreFault.load()) {
        static bool told = false;
        if (!told) {
            told = true;
            util::log("bodyshape: a game call faulted: Body Shape is off until you restart");
            util::toast("Body Shape: a game call failed; it's off until you restart (ViceHook.log)");
        }
        return;
    }
    if (g_poseFault.load() == 1) {
        g_poseFault.store(2);
        util::log("bodyshape: a fault inside the game's pose: face, fit, bounce and standing are off until you restart");
        util::toast("Body Shape: face, fit and bounce switched off after a fault (ViceHook.log)");
    }
    lgLoad();
    pauseTick(now);
    if (g_lg.on || g_lgWatch || g_lg.trigSlot >= 0 || g_lg.calOn || g_lg.itemMeals) {
        const int lgw = playedWho();
        if (g_lg.on) {
            lgStep(now, lgw);
            lgStepOther(lgw);
        }
        lgCal(now, lgw);
        lgMeals(lgw);
        lgItems(now, lgw);
        fitness::tick(now, lgw);
        {   // the world came back (a load): the played ped or the records changed
            static int gen = -1;
            static Ped ped{};
            const Ped me = game::me();
            const int g = fitness::generation();
            const bool changed = (gen >= 0 && g != gen) || (ped.a && (me.a != ped.a || me.b != ped.b));
            gen = g, ped = me;
            if (changed) g_lgWorldAt = now;
            saves::tick(now, changed);
        }
        for (int w = 0; w < 2; ++w)
            if (const float b = fitness::takeBites(w)) lgBites(w, b, now);
        lgNeighbours(now);
        lgPoll(now, lgw);
    }
    else if (g_lg.dirty && now >= g_lg.saveAt) { g_lg.dirty = false; lgSave(); }
    // Nothing set for either character and nothing of ours on the game: nothing to do (not even asking who is played).
    if (!anyActive(g_s[0]) && !anyActive(g_s[1]) && g_written.empty() && !g_sizeWritten && !g_face.live.load() && !g_bounce.live.load() &&
        !g_fit.live.load() && g_hlOff.load() == 0)
        return;
    const int who = playedWho();
    const int was = g_who;
    g_who = who;
    if (who != was && g_root >= 0) {
        const int m = ui::currentMenu();
        bool ours = m == g_root || m == g_faceMenu || m == g_fitMenu || m == g_bounceMenu;
        for (int g : g_groupMenu) ours = ours || m == g;
        for (int g : g_faceSect) ours = ours || m == g;
        if (ours) ui::refresh();
    }
    if (who < 0) {  // another model: its skeleton isn't shaped
        if (g_face.live.load() || g_bounce.live.load() || g_fit.live.load()) {
            g_face.live.store(nullptr);
            g_bounce.live.store(nullptr);
            g_fit.live.store(nullptr);
        }
        g_hlOff.store(0);
        return;
    }
    Shape& sh = g_s[who];
    const uintptr_t ped = uintptr_t(pedObject());
    if (!ped) return;
    if (ped != g_ped || who != g_pedWho) {
        // Jason and Lucia can share one ped: what was written for the one played before goes back to that one's own
        if (ped == g_ped && g_pedWho >= 0 && !g_written.empty()) {
            const uintptr_t store = storeOf(ped);
            for (const auto& w : g_written) {
                auto b = g_s[g_pedWho].base.find(w.first);
                if (store && b != g_s[g_pedWho].base.end()) guardedSet(store, w.first, b->second);
            }
        }
        if (ped == g_ped && g_pedWho >= 0 && g_sizeWritten && g_s[g_pedWho].own > 0) sizeSet(ped, g_s[g_pedWho].own - 1.f);
        g_written.clear();
        g_fights.clear();
        g_letGo.clear();
        g_sizeWritten = false;
        g_ped = ped, g_pedWho = who;
        g_boundSkel = 0;
        g_bodyDirty = true;
        g_baseRead = false;
    }
    // the character's own size and body, read the first time something is set, before anything of ours is on them
    // (kept in bodyshape.ini, so later starts and an Insert reload use the same)
    if (sh.own <= 0 && anyActive(sh)) {
        const float s = sizeNow(ped);
        if (s > 0.8f && s < 1.25f) {
            sh.own = s;
            util::log("bodyshape: %s's own size is %.3f", whoName(who), s);
            touch();
        }
    }
    if (!g_baseRead && anyBody(sh)) {
        if (const uintptr_t store = storeOf(ped)) {
            readBase(store, sh, who);
            g_baseRead = true;
        }
    }
    if (g_bodyDirty) {  // a slider moved: controls the game took back are tried again
        g_letGo.clear();
        g_fights.clear();
    }
    if ((anyBody(sh) && g_baseRead) || !g_written.empty()) applyBody(ped, sh, now);
    // size: held every frame (the game puts its own back); back to the character's own once. Not before the
    // character's own size is known (it's the floor).
    const float own = sh.own > 0 ? sh.own : 1.f;
    const float want = std::min(kMaxSize, std::max(own, own * sh.size / 100.f));
    if (sh.own > 0 && want > own + 1e-4f) {
        sizeSet(ped, want - 1.f);
        g_sizeWritten = true;
    } else if (g_sizeWritten) {
        sizeSet(ped, own - 1.f);
        g_sizeWritten = false;
    }
    const bool changed = g_bodyDirty || g_faceDirty || g_fitDirty || g_bounceDirty;
    g_bodyDirty = g_faceDirty = g_fitDirty = g_bounceDirty = false;
    applyPose(ped, sh, now, changed);
    if (g_lg.copies) {
        copiesScan(ped, who, now);
        copiesApply();
    } else if (!g_copies.empty()) {
        g_copies.clear();
    }
#else
    (void)now;
#endif
}

void off() {
#if defined(_WIN32) && defined(_MSC_VER)
    if (g_state > 0 && g_ped && g_pedWho >= 0) {
        if (const uintptr_t store = storeOf(g_ped))
            for (const auto& w : g_written) {
                auto b = g_s[g_pedWho].base.find(w.first);
                if (b != g_s[g_pedWho].base.end()) guardedSet(store, w.first, b->second);
            }
        if (g_sizeWritten && g_s[g_pedWho].own > 0) sizeSet(g_ped, g_s[g_pedWho].own - 1.f);
        util::log("bodyshape: the character's own body put back");
    }
    g_written.clear();
    g_sizeWritten = false;
    g_face.live.store(nullptr);
    g_bounce.live.store(nullptr);
    g_fit.live.store(nullptr);
    g_hlOff.store(0);
    g_ped = 0;
    g_pedWho = -1;
#endif
    if (g_dirtySave) {
        g_dirtySave = false;
        save();
    }
}

void shutdown(bool processExit) {
#if defined(_WIN32) && defined(_MSC_VER)
    // DllMain: no game calls. The stubs stay (they're never freed); only our callbacks go, once no thread is inside
    // them. When the whole game is exiting its other threads are gone already: nothing to wait for.
    g_face.live.store(nullptr);
    g_bounce.live.store(nullptr);
    g_fit.live.store(nullptr);
    g_hlOff.store(0);
    if (g_state > 0) {
        detachAll(!processExit);
        textDetach(!processExit);
    }
#else
    (void)processExit;
#endif
}

// ============================================================================================
//  The menu: Wardrobe > Body Shape
// ============================================================================================
namespace {
void refreshWho() {
#if defined(_WIN32) && defined(_MSC_VER)
    if (check()) g_who = playedWho();
#else
    g_who = g_simOn ? g_simWho : -1;
#endif
}
std::string status() {
    std::string why;
    if (!supported(&why)) return why;
    refreshWho();
    if (g_who < 0) return "Only on Jason or Lucia";
    return whoName(g_who);
}
bool usable(std::string* why) {
    if (!supported(why)) return false;
    refreshWho();
    if (g_who < 0) {
        if (why) *why = "Body Shape works on Jason and Lucia: play as one of them (another mod's model changer may have you in another body).";
        return false;
    }
    return true;
}
// A page that can't shape anything says why, and nothing else.
bool header(ui::Menu& m) {
    std::string why;
    if (usable(&why)) return true;
    m.info("Not Available", why, [why] { return i18n::tr(why); });
    return false;
}
float avgOf(const Shape& s, int kind) {
    float sum = 0;
    int n = 0;
    for (int i = 0; i < NC; ++i)
        if (kControls[i].kind == kind) sum += s.body[i], ++n;
    return n ? sum / n : 0.f;
}
void setAll(Shape& s, int kind, float v) {
    for (int i = 0; i < NC; ++i)
        if (kControls[i].kind == kind) s.body[i] = v;
}
// The body controls the character's body has (a man's body has no breast controls, say).
std::set<uint32_t> presentControls() {
    std::set<uint32_t> out;
#if defined(_WIN32) && defined(_MSC_VER)
    if (!check() || g_coreFault.load()) return out;
    if (const uintptr_t store = storeOf(uintptr_t(pedObject()))) {
        dofsOf(store, g_dofs);
        for (const Dof& d : g_dofs) out.insert(d.id);
    }
#endif
    return out;
}
float rnd(float lo, float hi) { return lo + (hi - lo) * float(rand() % 10001) / 10000.f; }
float snap(float v, float step) { return std::round(v / step) * step; }

void randomBody(Shape& s) {
    const float fat = rnd(-45.f, 70.f), mus = rnd(-10.f, 60.f);
    for (int i = 0; i < NC; ++i) {
        const Control& c = kControls[i];
        if (c.kind == 1) s.body[i] = snap(fat + rnd(-15.f, 15.f), 5.f);
        else if (c.kind == 2) s.body[i] = snap(mus + rnd(-12.f, 12.f), 5.f);
        else s.body[i] = snap(c.less ? rnd(-40.f, 45.f) : rnd(-15.f, 50.f), 5.f);
    }
}
void randomFace(Shape& s) {
    for (int i = 0; i < NF; ++i) s.face[i] = kFace[i].random ? snap(rnd(-60.f, 60.f), 5.f) : 0.f;
}

void groupPage(ui::Menu& m, int g) {
    if (!header(m)) return;
    Shape& s = cur();
    const std::set<uint32_t> have = presentControls();  // empty: not known (no game, loading): every row shows
    for (int i = 0; i < NC; ++i) {
        const Control& c = kControls[i];
        if (c.group != g || (!have.empty() && !have.count(c.more))) continue;
        const bool pair = c.less != 0;
        std::string desc = c.kind == 1 ? "Fat here: right is more, left is less than the character's own. Body Fat moves it with the rest."
                         : c.kind == 2 ? "Muscle here: right is more. Body Muscle moves it with the rest."
                         : pair ? "Right is more, left is less than the character's own."
                                : "Right is more than the character's own.";
        m.real(c.label, &s.body[i], pair ? -100.f : -50.f, 150.f, 5.f, "%+.0f%%", desc, [] { g_bodyDirty = true; touch(); }).exp();
    }
    m.action("Reset This Page", "Every slider on this page back to the character's own.", [g] {
        Shape& s = cur();
        for (int i = 0; i < NC; ++i)
            if (kControls[i].group == g) s.body[i] = 0;
        g_bodyDirty = true;
        touch();
        ui::refresh();
    });
}

void facePage(ui::Menu& m, int sect) {
    if (!header(m)) return;
    Shape& s = cur();
    for (int i = 0; i < NF; ++i) {
        if (kFace[i].section != sect) continue;
        m.real(kFace[i].label, &s.face[i], -100.f, 100.f, 5.f, "%+.0f%%", "Right is more, left is less. 0 is the character's own.",
               [] { g_faceDirty = true; touch(); }).exp();
    }
}
// ---- Live Gain page (fork addition) ----
int lgWho() { return g_who == JASON ? JASON : LUCIA; }
std::string lgStatus() {
    const int w = lgWho();
    char b[160];
    if (!g_lg.hasTarget[w]) snprintf(b, sizeof b, "%s: no full weight set yet", whoName(w));
    else if (!g_lg.on) snprintf(b, sizeof b, "Off (%s at %.0f%%)", whoName(w), double(g_lg.goal[w]));
    else if (!g_lg.charOn[w]) snprintf(b, sizeof b, "%s doesn't gain (Who Gains)", whoName(w));
    else if (std::fabs(g_lg.prog[w] - g_lg.goal[w]) < 0.05f) snprintf(b, sizeof b, "%s: %.0f%%", whoName(w), double(g_lg.prog[w]));
    else snprintf(b, sizeof b, "%s: %.1f%% %s %.0f%%", whoName(w), double(g_lg.prog[w]),
                  g_lg.prog[w] < g_lg.goal[w] ? "growing to" : "shrinking to", double(g_lg.goal[w]));
    return b;
}
void lgMeal(float sign) {
    const int w = lgWho();
    if (!g_lg.hasTarget[w]) { util::toast("Live Gain: set a full weight first"); return; }
    if (!g_lg.charOn[w]) { util::toast("Live Gain: %s doesn't gain (Who Gains)", whoName(w)); return; }
    g_lg.goal[w] = std::min(100.f, std::max(0.f, g_lg.goal[w] + sign * g_lg.meal));
    if (sign > 0) lgFullAdd(w, 1.f, util::now());
    lgTouch();
    util::toast("Live Gain: %s %s to %.0f%%", whoName(w), sign > 0 ? "growing" : "slimming", double(g_lg.goal[w]));
    ui::refresh();
}
// ---- Live Gain pages (build 8: grouped) ----
int g_lgWhoUi = 0;
const std::vector<std::string> kWhoGains = {"Both", "Lucia Only", "Jason Only"};
void lgWhoGains(ui::Menu& m) {
    g_lgWhoUi = g_lg.charOn[0] && g_lg.charOn[1] ? 0 : g_lg.charOn[1] ? 1 : 2;
    m.list("Who Gains", &g_lgWhoUi, kWhoGains, "Which characters Live Gain shapes. A character left out goes back to their own "
           "body, and their Body Shape sliders are yours again; their weight is kept for when they're back in.", [] {
               const bool was[2] = {g_lg.charOn[0], g_lg.charOn[1]};
               g_lg.charOn[0] = g_lgWhoUi != 1;  // Jason
               g_lg.charOn[1] = g_lgWhoUi != 2;  // Lucia
               for (int w = 0; w < 2; ++w) {
                   if (was[w] && !g_lg.charOn[w]) {  // left out: back to the own body
                       lgCompose(g_s[w], w, 0.f, 0.f);
                       g_faceDirty = g_fitDirty = g_bounceDirty = true;
                       touch();
                   }
                   g_lg.shown[w] = g_lg.fullShown[w] = -1.f;
               }
               lgTouch();
               ui::refresh();
           }).exp();
}
std::string lgCalText() {
    if (!g_lg.calOn) return "Off";
    if (!lgCalLive(util::now())) return "Not found";
    const float v = g_lg.calNow;
    const char* what = v >= g_lg.gainStart - 0.01f ? "every meal grows her" : v >= g_lg.lossBelow - 0.01f ? "maintaining" : "lean so far";
    return util::fmt("%.0f (%s)", double(std::round(v / kCalUnit) * kCalUnit), what);
}
std::string lgTonight() {
    if (!g_lg.on) return "Live Gain is off";
    if (!g_lg.charOn[lgWho()]) return util::fmt("%s doesn't gain", whoName(lgWho()));
    if (!lgCalLive(util::now())) return "Calories not read";
    const float day = std::round(g_lg.calNow / kCalUnit) * kCalUnit;
    if (g_lg.lossOn && day < g_lg.lossBelow - 0.01f) return util::fmt("Slims %.1f%%", double(lgLossAmount(day)));
    return "Keeps her weight";
}
void lgReshape(int w);
Shape slidersOf(const Shape& s);
// 1.0.0: the pace, in plain terms: weight per day of eating double, and per lean night
const std::vector<std::string> kPaceNames = {"Slow", "Normal", "Fast", "Custom"};
const float kPacePerCal[3] = {0.1f, 0.2f, 0.4f}, kPaceMeal[3] = {3.f, 5.f, 10.f};
int g_lgPaceUi = 1;
void lgSetPace(int p) {
    g_lg.pace = p;
    if (p >= 0 && p < 3) g_lg.perCal = kPacePerCal[p], g_lg.meal = kPaceMeal[p];
    lgTouch();
}
std::string lgPaceText() {
    if (g_lg.perCal <= 0.f) return "no gain";
    const float days = 100.f / (g_lg.perCal * 100.f);
    return util::fmt("full weight after about %.0f days of eating double; a lean night takes %.0f%% off", double(days),
                     double(g_lg.lossSame ? g_lg.meal : g_lg.lossPct));
}
void lgPaceList(ui::Menu& m) {
    g_lgPaceUi = g_lg.pace;
    m.list("Pace", &g_lgPaceUi, kPaceNames, "How fast weight comes and goes. Slow: full weight after about 10 days of eating twice a day's "
           "food, 3% off a lean night. Normal: about 5 days, 5% off. Fast: about 2.5 days, 10% off. Custom: Growth and Daily Loss.",
           [] { lgSetPace(g_lgPaceUi); ui::refresh(); }).exp();
}
void lgPage(ui::Menu& m) {
    lgLoad();
    m.info("Status", "Live Gain moves the body from the character's own (0%) toward the full-weight shape (100%). "
                     "It sets Body Shape's sliders for you while it's on.", [] { return lgStatus(); });
    if (!header(m)) return;
    m.info("Calories Today", "The day's calories as the game keeps them: 100 is a full day's need, 125 the cap.", [] { return lgCalText(); });
    m.info("If She Slept Now", "What tonight's sleep would do, from the calories so far.", [] { return lgTonight(); });
    m.toggle("Live Gain", &g_lg.on, "On: the body follows the weight and grows as they eat. Off: the body stays as it is "
             "and Body Shape's sliders are yours again.", [] {
                 g_lg.shown[0] = g_lg.shown[1] = -1.f;
                 lgTouch();
             }).exp();
    m.toggle("Hold Weight", &g_lg.hold, "On: eating and sleeping don't change the weight (fullness still comes and goes). Off: as usual.",
             [] { lgTouch(); }).exp();
    lgWhoGains(m);
    lgPaceList(m);
    m.info("At This Pace", "", [] { return lgPaceText(); });
    m.link("Gain Order", g_lgOrderMenu, "Which body regions fill in first: Balanced, Apple, Pear, Hourglass, Even or your own timing.");
    m.link("Full Weight", g_lgTargetMenu, "The 100% shape, keyframes in between, the pause menu's weight and arms at full hips.");
    m.link("Fullness", g_lgFullMenu, "The belly swelling after eating, settling over a few game hours.");
    m.link("Growth", g_lgGrowthMenu, "The pace's numbers: gain per day of calories, where gain starts, settle time.");
    m.link("Daily Loss", g_lgLossMenu, "Slimming after a lean day and a night's sleep.");
    m.link("Eating", g_lgMealsMenu, "How meals are counted: the game's bites, or finished food when bites can't be read.");
    m.link("Weight History", g_lgHistMenu, "Each day's weight, kept in BodyKit\\history.csv.");
    m.link("Profiles", g_lgProfMenu, "Share a body: export the full weight, keyframes and order to a file, or use one someone sent.");
    m.link("Testing", g_lgTestMenu, "Set the weight by hand, and Ate a Meal / Burn It Off.");
    if (g_lgDev) m.link("Diagnostics", g_lgDiagMenu, "Logging and the older meal triggers (attribute slot, memory counter).");
}
void lgTestPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    const int w = lgWho();
    g_lgGoalUi = g_lg.goal[w];
    m.real("Weight", &g_lgGoalUi, 0.f, 100.f, 1.f, "%.0f%%", "Where the body is heading: 0% is the character's own, 100% the full weight. "
           "It eases there over the settle time.", [] { g_lg.goal[lgWho()] = g_lgGoalUi; lgTouch(); }).exp();
    m.action("Ate a Meal", "Raise the weight by Gain Per Meal (and fill the belly). Bind a key to it in Settings.", [] { lgMeal(1.f); }).exp();
    m.action("Burn It Off", "Lower the weight by Gain Per Meal.", [] { lgMeal(-1.f); }).exp();
    m.action("Back to Own Body", "Weight to 0% at once.", [] {
        const int w = lgWho();
        g_lg.prog[w] = g_lg.goal[w] = 0.f;
        g_lg.shown[w] = -1.f;
        lgTouch();
        ui::refresh();
    });
}
// ---- 1.0.0: weight history ----
struct HistRow { std::string when; int day; float weight[2]; };
std::vector<HistRow> g_hist;
void lgHistoryAdd(int gameDay) {
    char when[32] = "";
    const std::time_t t = std::time(nullptr);
    if (const std::tm* lt = std::localtime(&t)) std::strftime(when, sizeof when, "%Y-%m-%d %H:%M", lt);
    HistRow r{when, gameDay, {g_lg.goal[0], g_lg.goal[1]}};
    g_hist.push_back(r);
    if (g_hist.size() > 60) g_hist.erase(g_hist.begin());
    const std::wstring path = util::dataDir() + L"history.csv";
    const bool fresh = !util::fileExists(path);
    if (FILE* f = _wfopen(path.c_str(), L"ab")) {
        if (fresh) fputs("real time,game day,lucia weight %,jason weight %,save slot\r\n", f);
        fprintf(f, "%s,%d,%.1f,%.1f,%d\r\n", when, gameDay, double(r.weight[1]), double(r.weight[0]), saves::loaded());
        fclose(f);
    }
}
void lgHistPage(ui::Menu& m) {
    lgLoad();
    const int w = lgWho();
    m.info("Kept In", "Every new game day adds a row to BodyKit\\history.csv (open it in a spreadsheet).", [] { return std::string("history.csv"); });
    if (g_hist.empty()) {
        m.info("No Days Yet", "A row is added when the game's day changes.", [] { return std::string("play a day"); });
        return;
    }
    const size_t from = g_hist.size() > 14 ? g_hist.size() - 14 : 0;
    for (size_t i = g_hist.size(); i-- > from;) {
        const HistRow r = g_hist[i];
        const float v = r.weight[w];
        const int bars = int(std::lround(v / 5.f));
        m.info(util::fmt("Day %d", r.day), r.when, [v, bars] { return util::fmt("%3.0f%% %s", double(v), std::string(size_t(std::max(0, bars)), '|').c_str()); });
    }
}
void lgGrowthPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    m.info("Calories Today", "The day's calorie intake as the game keeps it: 100 is a full day's need.", [] {
        if (!g_lg.calOn) return std::string("Off");
        if (!lgCalLive(util::now())) return std::string("Not found");
        char b[48];
        snprintf(b, sizeof b, "%.1f", double(g_lg.calNow));
        return std::string(b);
    });
    lgPaceList(m);
    m.toggle("Calorie Trigger", &g_lg.calOn, "Every meal grows the body: each rise of the day's calorie intake adds Gain Per Day "
             "of Calories, in proportion. The slot trigger below is only used while the calorie value can't be read.", [] {
                 g_lg.calLast = -1.f;
                 lgTouch();
             }).exp();
    g_lgPerDayUi = g_lg.perCal * 100.f;
    m.real("Gain Per Day of Calories", &g_lgPerDayUi, 1.f, 200.f, 1.f, "%.0f%%", "Weight added for a full day's calories (100), "
           "split across the bites: at 20%, a meal worth 25 calories past Gain Starts At adds 5%.", [] {
               g_lg.perCal = g_lgPerDayUi / 100.f;
               g_lg.pace = 3;
               lgTouch();
           }).exp();
    m.real("Gain Starts At", &g_lg.gainStart, 0.f, 125.f, kCalUnit, "%.0f calories", "Only calories eaten above this grow the body. "
           "125 is the game's daily cap: then only meals past the cap count (with a meal counter, or Ate a Meal).", [] { lgTouch(); }).exp();
    m.real("Gain Per Meal", &g_lg.meal, 0.5f, 50.f, 0.5f, "%.1f%%", "How much Ate a Meal adds, and a finished meal when bites can't be "
           "counted. With Loss Same As Gain on, also what a lean night takes off.", [] { g_lg.pace = 3; lgTouch(); });
    m.real("Settle Time", &g_lg.settle, 5.f, 1800.f, 5.f, "%.0f s", "How long one meal takes to show in full: lower is faster growth.",
           [] { lgTouch(); });
}
void lgLossPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    m.info("If She Slept Now", "What tonight's sleep would do, from the calories so far.", [] { return lgTonight(); });
    m.toggle("Daily Loss", &g_lg.lossOn, "When she sleeps through a day that ended below Loss Below, she slims by the loss amount.",
             [] { lgTouch(); }).exp();
    m.real("Loss Below", &g_lg.lossBelow, 0.f, 125.f, kCalUnit, "%.0f calories", "A day that ends below this, asleep, is a lean day.",
           [] { lgTouch(); }).exp();
    m.toggle("Loss Same As Gain", &g_lg.lossSame, "On: a lean day takes off Gain Per Meal. Off: it takes off Daily Loss Amount.",
             [] { lgTouch(); }).exp();
    m.real("Daily Loss Amount", &g_lg.lossPct, 0.f, 100.f, 0.5f, "%.1f%%", "Weight lost for a lean day when Loss Same As Gain is off.",
           [] { lgTouch(); }).exp();
    m.toggle("Scale Loss By Shortfall", &g_lg.lossScale, "On: a day just under Loss Below loses a little, a day of nothing loses the full amount.",
             [] { lgTouch(); }).exp();
}
void lgMealsPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    m.info("The Game's Records", "Each character's day of calories, and each bite past the cap, read from the game's fitness script "
           "(Heavy Weight's research). When they can't be read, finished meals below are counted instead.", [] { return fitness::status(); });
    if (fitness::bitesOn()) {
        m.info("Meals", "Every bite counts by its food: a burger more than a snack. Nothing to set up.", [] { return std::string("counted by bites"); });
        if (!g_lgDev) return;
    }
    m.toggle("Meals From Eating", &g_lg.itemMeals, "Each food she finishes eating is one meal: past Gain Starts At it adds Gain Per "
             "Meal. Picking food up and putting it down doesn't count.", [] { lgTouch(); }).exp();
    static int foodModeUi = 0;
    foodModeUi = g_lg.foodMode;
    m.list("Food Counted", &foodModeUi, {"Any Food", "Learned Only"}, "Any Food: anything she takes bites of counts, no setup. If "
           "something that isn't food counts (a drink or a cigarette, say), use Not Food: Last Item right after. Learned Only: only "
           "foods taught with Learn Food Item.", [] {
               g_lg.foodMode = foodModeUi;
               lgTouch();
           }).exp();
    m.action("Not Food: Last Item", "The item she just finished (up to 2 minutes ago) never counts as a meal again, and the meal it "
             "just counted is taken back.", [] {
                 const double now = util::now();
                 const uint32_t id = g_lgItRun && g_lgItCurId ? g_lgItCurId : (now - g_lgItLastAt < 120.0 ? g_lgItDoneId : 0);
                 if (!id) { util::toast("Live Gain: no item in the last 2 minutes (or the game gave it no id)"); return; }
                 if (!lgIsNotFood(id) && g_lg.notFood.size() < 64) g_lg.notFood.push_back(id);
                 g_lg.foodItems.erase(std::remove(g_lg.foodItems.begin(), g_lg.foodItems.end(), id), g_lg.foodItems.end());
                 bool undone = false;
                 if (g_lgLastMeal.id == id && now - g_lgLastMeal.at < 120.0 && g_lgLastMeal.who >= 0) {
                     const int w = g_lgLastMeal.who;
                     g_lg.goal[w] = std::max(0.f, g_lg.goal[w] - g_lgLastMeal.goal);
                     g_lgMealPending = std::max(0.f, g_lgMealPending - g_lgLastMeal.pend);
                     g_lg.full[w] = std::max(0.f, g_lg.full[w] - g_lgLastMeal.full);
                     g_lgLastMeal.id = 0;
                     undone = true;
                 }
                 lgTouch();
                 util::log("livegain: item %08X marked Not Food%s", id, undone ? ", its meal taken back" : "");
                 util::notify("Live Gain: item %08X is not food%s", id, undone ? " (meal taken back)" : "");
                 ui::refresh();
             }).exp();
    m.info("Not Food", "Items that never count (livegain.ini not_food).", [] { return util::fmt("%d items", int(g_lg.notFood.size())); });
    m.action("Clear Not Food List", "Everything she eats can count again.", [] {
        g_lg.notFood.clear();
        lgTouch();
        util::toast("Live Gain: Not Food list cleared");
        ui::refresh();
    });
    m.action("Learn Food Item", "For Learned Only. Press while she eats (or within 15 s after): what she's eating is remembered as "
             "food (its item id, or the eating motion's states when the game gives no id).", [] {
                 const double now = util::now();
                 const bool recent = now - g_lgItLastAt < 15.0;
                 const uint32_t id = g_lgItId ? g_lgItId : (recent ? g_lgItLast : 0);
                 const std::vector<uint32_t>& states = g_lgItRun ? g_lgItStates : (recent ? g_lgItLastStates : g_lgItStates);
                 if (!id && states.empty()) {
                     util::toast("Live Gain: she isn't eating (pick up the food first; the menu reads it while open)");
                     return;
                 }
                 int added = 0;
                 if (id && !lgIsFood(id) && g_lg.foodItems.size() < 64) { g_lg.foodItems.push_back(id); ++added; }
                 for (uint32_t st : states)
                     if (!lgIsFoodState(st) && g_lg.foodStates.size() < 64) { g_lg.foodStates.push_back(st); ++added; }
                 lgTouch();
                 if (added) util::notify("Live Gain: learned as food (%d new; %d states, %d items known)", added, int(g_lg.foodStates.size()),
                                         int(g_lg.foodItems.size()));
                 else util::toast("Live Gain: already known as food");
                 ui::refresh();
             }).exp();
    m.info("Food Known", "Eating states and item ids learned as food (livegain.ini food_states, food_items).",
           [] { return util::fmt("%d states, %d items", int(g_lg.foodStates.size()), int(g_lg.foodItems.size())); });
    m.action("Forget Food Items", "Clears the learned food items.", [] {
        g_lg.foodItems.clear();
        g_lg.foodStates.clear();
        lgTouch();
        util::toast("Live Gain: food cleared");
        ui::refresh();
    });
}
void lgTargetPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    m.action("Set Full Weight From Current Sliders", "Saves Body Shape's sliders as they are now as the 100% shape for this "
             "character. Live Gain must be off (it sets the sliders itself while on).", [] {
                 const int w = lgWho();
                 if (lgActive(w)) { util::toast("Live Gain: turn it off first, then set the full weight"); return; }
                 const Shape& s = cur();
                 Shape t;
                 for (int i = 0; i < NC; ++i) t.body[i] = s.body[i];
                 t.size = s.size;
                 for (int i = 0; i < NF; ++i) t.face[i] = s.face[i];
                 for (int i = 0; i < NFIT; ++i) t.fit[i] = s.fit[i];
                 for (int i = 0; i < 4; ++i) t.bounce[i] = s.bounce[i];
                 g_lg.target[w] = t;
                 g_lg.hasTarget[w] = anyActive(t);
                 g_lg.prog[w] = g_lg.goal[w] = 100.f;
                 lgTouch();
                 util::notify("Live Gain: %s's full weight saved", whoName(w));
                 ui::refresh();
             }).exp();
    m.link("Saved Shapes", g_shapeMenu, "Save the sliders to a slot, load one back, or use a slot as the full weight.");
    m.link("Keyframes", g_lgKeyMenu, "Shapes at points in between (30%, 60%...): the body passes through each on its way to full weight.");
    const int w = lgWho();
    m.real("Arms Clear Hips", &g_lg.armsMax[w], 0.f, 30.f, 1.f, "%.0f deg", "How far out hanging arms are held at full hips, so they don't "
           "go through them. It grows with the hips' weight; bent, raised or reaching arms are left alone. 0: off.",
           [] { lgReshape(lgWho()); }).exp();
    m.toggle("Shape Every Copy", &g_lg.copies, "The companion, the wardrobe's preview and the pause menu's model get the same body. Off: "
             "only the character you play.", [] { lgTouch(); }).exp();
    m.toggle("Weight In Pause Menu", &g_lg.pauseOn, "The pause menu's WEIGHT line follows Live Gain: the game's own number at 0%, "
             "Full Weight at 100%, in between in proportion. The game's own number comes back when Live Gain is off for them.",
             [] { lgTouch(); }).exp();
    m.real("Full Weight", &g_lg.fullLb[w], 100.f, 900.f, 5.f, "%.0f lb", "What the pause menu shows for this character at 100%. "
           "The game shows kilograms instead if it's set to metric.", [] { lgTouch(); }).exp();
    m.info("Pause Menu Shows", "The last WEIGHT the pause menu made, and the game's own number for it.", [] { return pauseText(); });
}
Shape slidersOf(const Shape& s);
// ---- 1.0.0: keyframes ----
float g_lgKeyAt = 50.f;
void lgKeyPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    const int w = lgWho();
    m.info("How It Works", "A keyframe is a shape at a point of the weight. Between 0% (the character's own), the keyframes and 100% "
           "(the full weight), each region blends from one to the next, at its own Gain Order timing.",
           [w] { return util::fmt("%d keyframe%s", int(g_lg.keys[w].size()), g_lg.keys[w].size() == 1 ? "" : "s"); });
    for (const auto& k : g_lg.keys[w]) {
        const float at = k.at;
        m.action(util::fmt("Remove Keyframe At %.0f%%", double(at)), "Takes this keyframe out; the body blends past it.", [at] {
            auto& ks = g_lg.keys[lgWho()];
            ks.erase(std::remove_if(ks.begin(), ks.end(), [at](const LiveGain::Key& x) { return x.at == at; }), ks.end());
            lgReshape(lgWho());
            ui::refresh();
        });
    }
    m.real("Keyframe Point", &g_lgKeyAt, 5.f, 95.f, 5.f, "%.0f%%", "Where the next keyframe goes.", nullptr).exp();
    m.action("Save Sliders As Keyframe", "Body Shape's sliders as they are now become the shape at Keyframe Point (replacing one "
             "already there). Live Gain must be off: shape the body first, then save it here.", [] {
                 const int w = lgWho();
                 if (lgActive(w)) { util::toast("Live Gain: turn it off first, then shape the body and save it here"); return; }
                 auto& ks = g_lg.keys[w];
                 ks.erase(std::remove_if(ks.begin(), ks.end(), [](const LiveGain::Key& x) { return x.at == g_lgKeyAt; }), ks.end());
                 if (ks.size() >= 4) { util::toast("Live Gain: 4 keyframes at most (remove one first)"); return; }
                 LiveGain::Key k{g_lgKeyAt, slidersOf(cur())};
                 ks.push_back(k);
                 std::sort(ks.begin(), ks.end(), [](const LiveGain::Key& x, const LiveGain::Key& y) { return x.at < y.at; });
                 lgReshape(w);
                 util::notify("Live Gain: %s's keyframe at %.0f%% saved", whoName(w), double(g_lgKeyAt));
                 ui::refresh();
             }).exp();
    m.action("Clear Keyframes", "Only the full weight again: every region blends straight to it.", [] {
        g_lg.keys[lgWho()].clear();
        lgReshape(lgWho());
        ui::refresh();
    });
}
// ---- 1.0.0: profiles (BodyKit\\profiles\\*.ini): the full weight, keyframes, order, arms and pause weight ----
std::wstring profilesDir() {
    const std::wstring d = util::dataDir() + L"profiles\\";
#if defined(_WIN32)
    CreateDirectoryW(d.c_str(), nullptr);
#endif
    return d;
}
std::vector<std::wstring> profileFiles() {
    std::vector<std::wstring> out;
#if defined(_WIN32) && defined(_MSC_VER)
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((profilesDir() + L"*.ini").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && out.size() < 20) out.push_back(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
#endif
    std::sort(out.begin(), out.end());
    return out;
}
std::string narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s += c < 128 ? char(c) : '_';
    return s;
}
void profileExport(int w) {
    util::Ini ini;
    ini.set("bodykit_profile", "1");
    ini.set("character", whoKey(w));
    lgWriteShape(ini, "full.", g_lg.target[w]);
    std::string list;
    for (const auto& k : g_lg.keys[w]) {
        list += (list.empty() ? "" : ",") + util::fmt("%.0f", double(k.at));
        lgWriteShape(ini, util::fmt("key%.0f.", double(k.at)), k.s);
    }
    ini.set("keys", list);
    ini.set("order", g_lg.order[w] == kOrderCustom ? "custom" : kOrder[g_lg.order[w]].key);
    for (int r = 0; r < R_COUNT; ++r) ini.set(std::string("order.") + kRegionKey[r], util::fmt("%g,%g", double(g_lg.win[w][r][0]), double(g_lg.win[w][r][1])));
    ini.set("arms_out", util::fmt("%g", double(g_lg.armsMax[w])));
    ini.set("full_lb", util::fmt("%g", double(g_lg.fullLb[w])));
    for (int i = 0; i < NC; ++i)
        if (g_lg.fullBody[w][i] != 0) ini.set(std::string("fullness.") + kControls[i].key, util::fmt("%g", double(g_lg.fullBody[w][i])));
    int n = 1;
    std::wstring path;
    do path = profilesDir() + std::wstring(whoKey(w), whoKey(w) + strlen(whoKey(w))) + L"-" + std::to_wstring(n++) + L".ini";
    while (util::fileExists(path) && n < 1000);
    if (ini.save(path, "# A BodyKit body profile: copy it into BodyKit\\profiles and use it from Live Gain > Profiles.\r\n"))
        util::notify("BodyKit: profile saved as %s", narrow(path.substr(profilesDir().size())).c_str());
    else
        util::toast("BodyKit: the profile couldn't be written");
}
void profileImport(int w, const std::wstring& file) {
    util::Ini ini;
    if (!ini.load(profilesDir() + file) || ini.get("bodykit_profile").empty()) { util::toast("BodyKit: that isn't a BodyKit profile"); return; }
    Shape t;
    lgReadShape(ini, "full.", t);
    if (!anyActive(t)) { util::toast("BodyKit: that profile has no full weight"); return; }
    g_lg.target[w] = t;
    g_lg.hasTarget[w] = true;
    g_lg.keys[w].clear();
    const std::string list = ini.get("keys", "");
    for (size_t a = 0; a < list.size() && g_lg.keys[w].size() < 4;) {
        size_t b = list.find(',', a);
        if (b == std::string::npos) b = list.size();
        const float at = float(atof(list.substr(a, b - a).c_str()));
        if (at >= 5.f && at <= 95.f) {
            LiveGain::Key k{at, Shape{}};
            lgReadShape(ini, util::fmt("key%.0f.", double(at)), k.s);
            g_lg.keys[w].push_back(k);
        }
        a = b + 1;
    }
    std::sort(g_lg.keys[w].begin(), g_lg.keys[w].end(), [](const LiveGain::Key& x, const LiveGain::Key& y) { return x.at < y.at; });
    const std::string o = ini.get("order", "balanced");
    g_lg.order[w] = kOrderCustom;
    for (int k = 0; k < kOrderPresets; ++k) if (o == kOrder[k].key) g_lg.order[w] = k;
    for (int r = 0; r < R_COUNT; ++r) {
        float x = 0, y = 0;
        const std::string v = ini.get(std::string("order.") + kRegionKey[r], "");
        if (sscanf(v.c_str(), "%f,%f", &x, &y) == 2) g_lg.win[w][r][0] = lgClamp(x, 0.f, 95.f), g_lg.win[w][r][1] = lgClamp(y, g_lg.win[w][r][0] + 5.f, 100.f);
    }
    g_lg.armsMax[w] = lgClamp(ini.getf("arms_out", g_lg.armsMax[w]), 0.f, 30.f);
    g_lg.fullLb[w] = lgClamp(ini.getf("full_lb", g_lg.fullLb[w]), 100.f, 900.f);
    for (int i = 0; i < NC; ++i) g_lg.fullBody[w][i] = lgClamp(ini.getf(std::string("fullness.") + kControls[i].key, g_lg.fullBody[w][i]), -100.f, 150.f);
    lgReshape(w);
    util::notify("BodyKit: %s uses the profile %s", whoName(w), narrow(file).c_str());
}
void lgProfPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    m.action("Export This Character's Body", "Writes the full weight, keyframes, Gain Order, Arms Clear Hips, Full Weight (lb) and the "
             "fullness shape to BodyKit\\profiles\\<name>-<n>.ini, to share.", [] { profileExport(lgWho()); ui::refresh(); }).exp();
    const auto files = profileFiles();
    if (files.empty()) m.info("No Profiles Yet", "Put a profile's .ini in BodyKit\\profiles, then open this page again.", [] { return std::string(""); });
    for (const std::wstring& f : files)
        m.action("Use " + narrow(f), "This character's full weight, keyframes, order, arms and pause weight from the profile (the weight "
                 "itself stays).", [f] { profileImport(lgWho(), f); ui::refresh(); });
}

void lgDiagPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    m.toggle("Watch Stats (log)", &g_lgWatch, "Diagnostics: writes every change of the character's attribute ranks 0-35 to ViceHook.log "
             "(lines starting \"livegain watch:\"). Turn on, eat a meal, wait a minute, turn off.", [] { g_lgRankWho = -1; }).exp();
    m.toggle("Meal Counter (Memory)", &g_lg.mealOn, "Counts each rise of livegain.ini's meal_addr as a meal. Off unless you've found a real "
             "meal counter: 284346B6C turned out to be a timer.", [] { g_lg.mealHave = false; lgTouch(); }).exp();
    g_lgTrigUi = float(g_lg.trigSlot);
    m.real("Meal Trigger Slot", &g_lgTrigUi, -1.f, float(kLgSlots - 1), 1.f, "%.0f", "The attribute slot that rises when the character eats: "
           "each rise adds Gain Per Point. -1: meals by hand only. Find it with Watch Stats.", [] {
               g_lg.trigSlot = int(std::lround(g_lgTrigUi));
               g_lgRankWho = -1;
               lgTouch();
           }).exp();
    m.real("Gain Per Point", &g_lg.perPoint, 0.1f, 50.f, 0.1f, "%.1f%%", "How much each point the trigger slot rises adds.", [] { lgTouch(); }).exp();
}

// ---- Gain Order & Fullness (build 7) ----
int g_lgOrderUi = 1;
void lgReshape(int w) { g_lg.shown[w] = -1.f; g_lg.fullShown[w] = -1.f; lgTouch(); }
void lgOrderPage(ui::Menu& m) {
    lgLoad();
    const int w = lgWho();
    m.info("How It Works", "Each body region grows over its own part of the weight. At 100% every region reaches the full-weight "
           "shape, so the end result doesn't change: only the order it fills in. Slimming runs it backwards (last on, first off).",
           [w] { return util::fmt("%s at %.0f%%", whoName(w), double(g_lg.prog[w])); });
    std::vector<std::string> names;
    for (int k = 0; k < kOrderPresets; ++k) names.push_back(kOrder[k].name);
    names.push_back("Custom");
    g_lgOrderUi = g_lg.order[w];
    m.list("Gain Order", &g_lgOrderUi, names, "Even: everything grows together (the old behaviour). Balanced: belly and hips first, face "
           "last. Apple: belly, waist and back first. Pear: hips, butt and thighs first. Custom: your own windows below.", [] {
               const int w = lgWho();
               g_lg.order[w] = g_lgOrderUi;
               if (g_lgOrderUi < kOrderPresets)
                   for (int r = 0; r < R_COUNT; ++r)
                       g_lg.win[w][r][0] = kOrder[g_lgOrderUi].win[r][0], g_lg.win[w][r][1] = kOrder[g_lgOrderUi].win[r][1];
               lgReshape(w);
               ui::refresh();
           }).exp();
    m.link("Region Timing", g_lgRegionMenu, "Each region's own window: where it starts growing and where it's full.");
}
void lgRegionPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    const int w = lgWho();
    for (int r = 0; r < R_COUNT; ++r) {
        const float a = g_lg.win[w][r][0], b = g_lg.win[w][r][1];
        const std::string rate = util::fmt("At this window it grows %.1fx as fast as the overall weight.", double(100.f / std::max(5.f, b - a)));
        auto changed = [r] {
            const int w = lgWho();
            float& a = g_lg.win[w][r][0];
            float& b = g_lg.win[w][r][1];
            a = std::min(95.f, std::max(0.f, a));
            b = std::min(100.f, std::max(a + 5.f, b));
            g_lg.order[w] = kOrderCustom;
            g_lgOrderUi = kOrderCustom;
            lgReshape(w);
        };
        m.real(std::string(kRegionName[r]) + " Starts", &g_lg.win[w][r][0], 0.f, 95.f, 5.f, "%.0f%%",
               "The overall weight where this region starts to grow. " + rate, changed).exp();
        m.real(std::string(kRegionName[r]) + " Full By", &g_lg.win[w][r][1], 5.f, 100.f, 5.f, "%.0f%%",
               "The overall weight where this region reaches its full-weight shape. " + rate, changed).exp();
    }
}
void lgFullPage(ui::Menu& m) {
    lgLoad();
    if (!header(m)) return;
    const int w = lgWho();
    m.toggle("Fullness", &g_lg.fullOn, "Each meal swells the belly for a while on top of the weight; it settles over game time and "
             "sleeping empties it. Eating while hungry swells it less.", [] { lgReshape(lgWho()); }).exp();
    m.info("Fullness Now", "How full she is (100%: the whole fullness shape).",
           [w] { return util::fmt("%.0f%%", double(g_lg.fullNow[w])); });
    m.real("Fullness Per Meal", &g_lg.fullPerMeal, 0.f, 100.f, 5.f, "%.0f%%", "How much one meal fills her.", [] { lgTouch(); }).exp();
    m.real("Fullness When Slim", &g_lg.fullSlim, 0.f, 100.f, 5.f, "%.0f%%", "How much of the belly swelling shows on her own "
           "body. It grows with her belly to the full swelling once the belly region is at full weight, so a slim stomach "
           "rounds out a little instead of looking pregnant.", [] { lgReshape(lgWho()); }).exp();
    m.real("Fullness Settles In", &g_lg.fullHours, 0.5f, 24.f, 0.5f, "%.1f game h", "Game hours for a full belly (100%) to settle.",
           [] { lgTouch(); }).exp();
    m.action("Settle Fullness Now", "Empties the fullness at once.", [] {
        const int w = lgWho();
        g_lg.full[w] = 0.f;
        util::toast("Live Gain: fullness settled");
    });
}

// ---- Saved Shapes (BodyKit): 10 slots per character in BodyKit\shapes.ini ----
constexpr int kShapeSlots = 10;
int g_slot = 0;
std::wstring shapesPath() { return util::dataDir() + L"shapes.ini"; }
std::string slotPrefix(int w, int slot) { return util::fmt("%s.shape%d.", whoKey(w), slot + 1); }
bool slotSaved(int w, int slot) {
    util::Ini ini;
    return ini.load(shapesPath()) && ini.geti(slotPrefix(w, slot) + "saved", 0) == 1;
}
bool slotRead(int w, int slot, Shape& out) {
    util::Ini ini;
    if (!ini.load(shapesPath()) || ini.geti(slotPrefix(w, slot) + "saved", 0) != 1) return false;
    out = Shape{};
    lgReadShape(ini, slotPrefix(w, slot), out);
    return true;
}
void slotWrite(int w, int slot, const Shape* s) {  // nullptr: clear the slot
    util::Ini ini;
    ini.load(shapesPath());
    const std::string p = slotPrefix(w, slot);
    std::vector<std::pair<std::string, std::string>> keep;
    for (auto& kv : ini.kv)
        if (kv.first.compare(0, p.size(), p) != 0) keep.push_back(kv);
    ini.kv = keep;
    if (s) {
        ini.seti(p + "saved", 1);
        lgWriteShape(ini, p, *s);
    }
    if (!ini.save(shapesPath(), "# BodyKit Saved Shapes: each slot uses Body Shape's slider values. Safe to edit while the game is closed.\r\n"))
        util::log("could not write shapes.ini");
}
Shape slidersOf(const Shape& s) {  // the sliders only (not the character's own values)
    Shape t;
    for (int i = 0; i < NC; ++i) t.body[i] = s.body[i];
    t.size = s.size;
    for (int i = 0; i < NF; ++i) t.face[i] = s.face[i];
    for (int i = 0; i < NFIT; ++i) t.fit[i] = s.fit[i];
    for (int i = 0; i < 4; ++i) t.bounce[i] = s.bounce[i];
    t.stand = s.stand;
    return t;
}
void shapesPage(ui::Menu& m) {
    if (!header(m)) return;
    const int w = lgWho();
    m.info("Character", "Each character has their own 10 slots.", [] { return std::string(whoName(lgWho())); });
    for (int i = 0; i < kShapeSlots; ++i) {
        const bool saved = slotSaved(w, i);
        m.link(util::fmt("Shape %d", i + 1), g_slotMenu, saved ? "A saved shape: load it, use it as Live Gain's full weight, save over it or clear it."
                                                               : "Empty: save the current sliders here.",
               [i] { g_slot = i; });
        m.val([saved] { return std::string(saved ? "Saved" : "Empty"); });
    }
}
void slotPage(ui::Menu& m) {
    if (!header(m)) return;
    m.title = util::fmt("Shape %d", g_slot + 1);
    m.info("Slot", "", [] { return std::string(slotSaved(lgWho(), g_slot) ? "Saved" : "Empty"); });
    m.action("Save Current Sliders Here", "Body Shape's sliders as they are now (body, size, face, clothes fit, bounce) go into this slot.", [] {
        if (lgActive(lgWho()) && g_lg.prog[lgWho()] < 99.9f) {
            util::toast("Live Gain is on and below 100%%: the sliders are a share of its full weight. Turn it off first.");
            return;
        }
        const Shape t = slidersOf(cur());
        slotWrite(lgWho(), g_slot, &t);
        util::notify("BodyKit: %s's shape %d saved", whoName(lgWho()), g_slot + 1);
        ui::refresh();
    });
    m.action("Load Into Sliders", "This slot's shape goes onto Body Shape's sliders. Live Gain must be off (it sets the sliders itself).", [] {
        Shape t;
        if (!slotRead(lgWho(), g_slot, t)) { util::toast("Shape %d is empty", g_slot + 1); return; }
        if (lgActive(lgWho())) { util::toast("Turn Live Gain off first: it sets the sliders itself"); return; }
        Shape& s = cur();
        for (int i = 0; i < NC; ++i) s.body[i] = t.body[i];
        s.size = t.size;
        for (int i = 0; i < NF; ++i) s.face[i] = t.face[i];
        for (int i = 0; i < NFIT; ++i) s.fit[i] = t.fit[i];
        for (int i = 0; i < 4; ++i) s.bounce[i] = t.bounce[i];
        g_bodyDirty = g_faceDirty = g_fitDirty = g_bounceDirty = true;
        touch();
        util::notify("BodyKit: shape %d loaded", g_slot + 1);
    });
    m.action("Use As Full Weight", "Live Gain grows the character toward this shape (it becomes 100%).", [] {
        Shape t;
        if (!slotRead(lgWho(), g_slot, t)) { util::toast("Shape %d is empty", g_slot + 1); return; }
        const int w = lgWho();
        g_lg.target[w] = t;
        g_lg.hasTarget[w] = anyActive(t);
        g_lg.shown[w] = -1.f;
        lgTouch();
        util::notify("Live Gain: %s's full weight is now shape %d", whoName(w), g_slot + 1);
    });
    m.action("Clear This Slot", "Empties the slot.", [] {
        slotWrite(lgWho(), g_slot, nullptr);
        util::toast("Shape %d cleared", g_slot + 1);
        ui::refresh();
    });
}
}  // namespace

int liveGainMenu() { return g_lgMenu; }
int shapesMenu() { return g_shapeMenu; }
// 1.0.0: weights per save slot, in BodyKit\saves.ini: <slot>.<who>.weight and .full
void slotKeep(int slot) {
    lgLoad();
    util::Ini ini;
    const std::wstring path = util::dataDir() + L"saves.ini";
    ini.load(path);
    for (int w = 0; w < 2; ++w) {
        const std::string p = util::fmt("%d.%s.", slot, whoKey(w));
        ini.set(p + "weight", util::fmt("%.2f", double(g_lg.goal[w])));
        ini.set(p + "full", util::fmt("%.1f", double(g_lg.full[w])));
    }
    ini.save(path, "# BodyKit: each save slot's weights (SARC number), written as the game saves.\r\n");
}
void slotLoad(int slot) {
    lgLoad();
    util::Ini ini;
    if (!ini.load(util::dataDir() + L"saves.ini") || ini.get(util::fmt("%d.lucia.weight", slot)).empty()) {
        util::log("saves: slot %d loaded: no BodyKit weights kept with it yet, so the current ones stay (they go with it at its next save)", slot);
        return;
    }
    for (int w = 0; w < 2; ++w) {
        const std::string p = util::fmt("%d.%s.", slot, whoKey(w));
        const float v = lgClamp(ini.getf(p + "weight", g_lg.goal[w]), 0.f, 100.f);
        g_lg.goal[w] = g_lg.prog[w] = v;
        g_lg.full[w] = g_lg.fullNow[w] = lgClamp(ini.getf(p + "full", 0.f), 0.f, 100.f);
        g_lg.shown[w] = g_lg.fullShown[w] = -1.f;
    }
    g_lg.calValid = false;
    g_lg.calLast = -1.f;
    g_lgMealPending = 0.f;
    fitness::forget();
    lgTouch();
    util::log("saves: slot %d loaded: Lucia %.0f%%, Jason %.0f%%", slot, double(g_lg.goal[1]), double(g_lg.goal[0]));
    util::toast("BodyKit: save %d's weights (Lucia %.0f%%, Jason %.0f%%)", slot, double(g_lg.goal[1]), double(g_lg.goal[0]));
}
// The stats overlay (first press of the menu key): the landing page's numbers, nothing to select.
void hud(std::vector<std::pair<std::string, std::string>>& out) {
    lgLoad();
    out.push_back({"Character", i18n::tr(status())});
    std::string why;
    if (!usable(&why)) { out.push_back({"Not available", i18n::tr(why)}); return; }
    out.push_back({"Weight", lgStatus()});
    out.push_back({"Calories Today", lgCalText()});
    out.push_back({"Fullness", g_lg.fullOn ? util::fmt("%.0f%%", double(g_lg.fullNow[lgWho()])) : std::string("Off")});
    out.push_back({"If She Slept Now", lgTonight()});
    if (g_lg.hold) out.push_back({"Hold Weight", "on"});
    if (!g_lg.setupDone) out.push_back({"Setup", util::fmt("press %s again", ui::keyLabel(ui::settings.menuKey).c_str())});
}
bool needsSetup() { lgLoad(); return !g_lg.setupDone; }
// The landing page's summary: who, weight, calories, fullness, tonight; Live Gain on/off and Ate a Meal.
void landing(ui::Menu& m) {
    lgLoad();
    m.info("Character", "The story character you're playing; each has their own shape and weight.", [] { return i18n::tr(status()); });
    std::string why;
    if (!usable(&why)) { m.info("Not Available", why, [why] { return i18n::tr(why); }); return; }
    m.info("Weight", "Live Gain's weight: 0% is the character's own body, 100% the full-weight shape.", [] { return lgStatus(); });
    m.info("Calories Today", "The day's calories: 100 is a full day's need, 125 the game's cap.", [] { return lgCalText(); });
    m.info("Fullness", "How full she is after eating; it settles over a few game hours.", [] {
        const int w = lgWho();
        return g_lg.fullOn ? util::fmt("%.0f%%", double(g_lg.fullNow[w])) : std::string("Off");
    });
    m.info("If She Slept Now", "What tonight's sleep would do, from the calories so far.", [] { return lgTonight(); });
    if (!g_lg.setupDone) {  // 1.0.0: the first-run questions, until answered
        m.info("First-Time Setup", "Three choices, all changeable later under Live Gain. Then Done.", [] { return std::string("3 choices"); });
        lgWhoGains(m);
        static int body = 1;
        std::vector<std::string> names;
        for (int k = 0; k < kOrderPresets; ++k) names.push_back(kOrder[k].name);
        m.list("Body Type", &body, names, "Where the weight goes first, for both characters (Gain Order): Balanced, Apple (belly), "
               "Pear (hips, butt, thighs), Hourglass (bust and hips) or Even.", [] {
                   for (int w = 0; w < 2; ++w) {
                       g_lg.order[w] = body;
                       for (int r = 0; r < R_COUNT; ++r) g_lg.win[w][r][0] = kOrder[body].win[r][0], g_lg.win[w][r][1] = kOrder[body].win[r][1];
                       lgReshape(w);
                   }
               }).exp();
        lgPaceList(m);
        m.action("Done", "Saves these. Live Gain is on: eat past the game's 125-calorie cap and the weight goes up.", [] {
            g_lg.setupDone = true;
            g_lg.on = true;
            lgTouch();
            util::toast("BodyKit: set up. Eat past 125 calories and watch the overlay.");
            ui::refresh();
        }).exp();
        return;
    }
    m.toggle("Live Gain", &g_lg.on, "On: the body follows the weight and grows as they eat. Off: Body Shape's sliders are yours.", [] {
        g_lg.shown[0] = g_lg.shown[1] = -1.f;
        lgTouch();
    }).exp();
    m.toggle("Hold Weight", &g_lg.hold, "On: eating and sleeping don't change the weight. Off: as usual.", [] { lgTouch(); }).exp();
    lgWhoGains(m);
}
void ateMeal() { lgMeal(1.f); }

int buildMenu() {
    load();
    const int firstPage = ui::menuCount();  // every page made here keeps its values in bodyshape.ini, not Remember Options
    g_root = ui::create("Body Shape", "body_shape");
    for (int g = 0; g < G_COUNT; ++g) {
        g_groupMenu[g] = ui::create(kGroupName[g]);
        ui::get(g_groupMenu[g]).rebuild = [g](ui::Menu& m) { groupPage(m, g); };
    }
    g_faceMenu = ui::create("Face Shape");
    for (int f = 0; f < S_COUNT; ++f) {
        g_faceSect[f] = ui::create(kFaceSection[f]);
        ui::get(g_faceSect[f]).rebuild = [f](ui::Menu& m) { facePage(m, f); };
    }
    ui::get(g_faceMenu).rebuild = [](ui::Menu& m) {
        if (!header(m)) return;
        static const char* const desc[S_COUNT] = {"Head width, height and depth, the back of the head.", "Jaw and chin: size, width, forward, height.",
                                                  "Cheek fullness, out, height.", "Eye size, spacing, height and depth; iris and pupil size.",
                                                  "Ear size, out, height; earlobes, ear tips.", "Teeth size, throat, neck sides."};
        for (int f = 0; f < S_COUNT; ++f) m.link(kFaceSection[f], g_faceSect[f], desc[f]);
        m.action("Random Face", "A random face shape (again for another one).", [] { randomFace(cur()); g_faceDirty = true; touch(); ui::refresh(); }).exp();
        m.action("Reset Face", "Every face slider back to the character's own.", [] {
            for (float& v : cur().face) v = 0;
            g_faceDirty = true;
            touch();
            ui::refresh();
        });
    };
    g_fitMenu = ui::create("Clothes Fit");
    ui::get(g_fitMenu).rebuild = [](ui::Menu& m) {
        if (!header(m)) return;
        Shape& s = cur();
        for (int i = 0; i < NFIT; ++i)
            m.real(kFit[i].label, &s.fit[i], kFit[i].lo, kFitHi, 0.1f, "%+.1f cm", kFit[i].desc, [] { g_fitDirty = true; touch(); }).exp();
        m.action("Reset Clothes Fit", "Everything back to the game's own fit.", [] {
            for (float& v : cur().fit) v = 0;
            g_fitDirty = true;
            touch();
            ui::refresh();
        });
    };
    g_lgMenu = ui::create("Live Gain");
    ui::get(g_lgMenu).rebuild = [](ui::Menu& m) { lgPage(m); };
    g_lgOrderMenu = ui::create("Gain Order");
    ui::get(g_lgOrderMenu).rebuild = [](ui::Menu& m) { lgOrderPage(m); };
    g_lgRegionMenu = ui::create("Region Timing");
    ui::get(g_lgRegionMenu).rebuild = [](ui::Menu& m) { lgRegionPage(m); };
    g_lgFullMenu = ui::create("Fullness");
    ui::get(g_lgFullMenu).rebuild = [](ui::Menu& m) { lgFullPage(m); };
    g_lgGrowthMenu = ui::create("Growth");
    ui::get(g_lgGrowthMenu).rebuild = [](ui::Menu& m) { lgGrowthPage(m); };
    g_lgLossMenu = ui::create("Daily Loss");
    ui::get(g_lgLossMenu).rebuild = [](ui::Menu& m) { lgLossPage(m); };
    g_lgMealsMenu = ui::create("Meal Detection");
    ui::get(g_lgMealsMenu).rebuild = [](ui::Menu& m) { lgMealsPage(m); };
    g_lgTargetMenu = ui::create("Full Weight");
    ui::get(g_lgTargetMenu).rebuild = [](ui::Menu& m) { lgTargetPage(m); };
    g_lgDiagMenu = ui::create("Diagnostics");
    ui::get(g_lgDiagMenu).rebuild = [](ui::Menu& m) { lgDiagPage(m); };
    g_lgTestMenu = ui::create("Testing");
    ui::get(g_lgTestMenu).rebuild = [](ui::Menu& m) { lgTestPage(m); };
    g_lgKeyMenu = ui::create("Keyframes");
    ui::get(g_lgKeyMenu).rebuild = [](ui::Menu& m) { lgKeyPage(m); };
    g_lgHistMenu = ui::create("Weight History");
    ui::get(g_lgHistMenu).rebuild = [](ui::Menu& m) { lgHistPage(m); };
    g_lgProfMenu = ui::create("Profiles");
    ui::get(g_lgProfMenu).rebuild = [](ui::Menu& m) { lgProfPage(m); };
    g_shapeMenu = ui::create("Saved Shapes");
    ui::get(g_shapeMenu).rebuild = [](ui::Menu& m) { shapesPage(m); };
    g_slotMenu = ui::create("Shape");
    ui::get(g_slotMenu).rebuild = [](ui::Menu& m) { slotPage(m); };
    g_bounceMenu = ui::create("Bounce");
    ui::get(g_bounceMenu).rebuild = [](ui::Menu& m) {
        if (!header(m)) return;
        Shape& s = cur();
        for (int i = 0; i < 4; ++i)
            m.real(kBounce[i].label, &s.bounce[i], 0.f, kBounce[i].hi, i < 2 ? 10.f : 5.f, "%.0f%%", kBounce[i].desc, [] { g_bounceDirty = true; touch(); }).exp();
        m.action("Bounce Off", "Back to the game's own motion.", [] {
            Shape& s = cur();
            for (int i = 0; i < 4; ++i) s.bounce[i] = kBounce[i].def;
            g_bounceDirty = true;
            touch();
            ui::refresh();
        });
    };
    ui::get(g_root).rebuild = [](ui::Menu& m) {
        m.info("Character", "Body Shape changes the story character you play, Jason or Lucia, each with their own settings (kept in "
                            "BodyKit\\bodyshape.ini and put back every time you play them).", [] { return i18n::tr(status()); });
        if (!header(m)) return;
        if (lgActive(lgWho()))
            m.info("Live Gain Is On", "Live Gain sets the body, face, fit and bounce sliders from the weight while it's on: changes here "
                   "are overwritten. Turn it off to edit freely, or set the full weight under Live Gain > Full Weight.",
                   [] { return std::string("sliders follow the weight"); });
        Shape& s = cur();
        g_macro[0] = avgOf(s, 1);
        g_macro[1] = avgOf(s, 2);
        m.real("Body Fat", &g_macro[0], -100.f, 120.f, 5.f, "%+.0f%%", "Fat on every body part at once (right is more, left is less). The pages below fine-tune each part.",
               [] { setAll(cur(), 1, g_macro[0]); g_bodyDirty = true; touch(); }).exp();
        m.real("Body Muscle", &g_macro[1], -40.f, 120.f, 5.f, "%+.0f%%", "Muscle on every body part at once. The pages below fine-tune each part.",
               [] { setAll(cur(), 2, g_macro[1]); g_bodyDirty = true; touch(); }).exp();
        const float own = s.own > 0 ? s.own : 1.f;
        const float maxPct = std::floor(kMaxSize / own * 100.f);
        m.real("Body Size", &s.size, 100.f, maxPct, 1.f, "%.0f%%", "The whole body bigger, as a share of the character's own size (100%). Never smaller than their own.",
               [] { g_bodyDirty = true; touch(); }).exp();
        m.toggle("Stand Straight When Taller", &s.stand, "A body bigger than the character's own would stand and walk on bent knees (the game keeps the hips at "
                 "their usual height): this lifts the hips and straightens the legs, so the feet stay on the ground.", [] { g_bodyDirty = true; touch(); }).exp();
        for (int g = 0; g < G_COUNT; ++g) m.link(kGroupName[g], g_groupMenu[g], kGroupDesc[g]);
        m.link("Face Shape", g_faceMenu, "Head, jaw, chin, cheeks, eyes, ears, teeth and neck.");
        m.link("Clothes Fit", g_fitMenu, "Clothes further from the body or closer, in centimetres; shoulder width and arm length.");
        m.link("Bounce", g_bounceMenu, "Breast and butt bounce, softness and settling.");
        m.link("Reset", g_resetMenu, "Back to the character's own body.");
    };
    g_resetMenu = ui::create("Reset");
    ui::get(g_resetMenu).rebuild = [](ui::Menu& m) {
        if (!header(m)) return;
        m.action("Reset Body", "Every body slider and the size back to the character's own (face, fit and bounce stay).", [] {
            Shape& s = cur();
            for (float& v : s.body) v = 0;
            s.size = 100.f;
            g_bodyDirty = true;
            touch();
            ui::refresh();
        });
        m.action("Reset Everything", "Body, size, face, clothes fit and bounce all back to the character's own.", [] {
            Shape& s = cur();
            const auto base = s.base;
            const float own = s.own;
            s = Shape{};
            s.base = base, s.own = own;
            g_bodyDirty = g_faceDirty = g_fitDirty = g_bounceDirty = true;
            touch();
            ui::refresh();
            util::notify("Body Shape: %s's own body is back", i18n::tr(whoName(g_who)).c_str());
        });
    };
    for (int id = firstPage; id < ui::menuCount(); ++id) ui::get(id).remember = false;
    return g_root;
}

}  // namespace bodyshape
