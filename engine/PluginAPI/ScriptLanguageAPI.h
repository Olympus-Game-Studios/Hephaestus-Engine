#pragma once

/*
 * C ABI for scripting-language plugins.
 *
 * Plain C on purpose: a language plugin can be written in C, C++, Rust or Zig,
 * or wrap an embedded runtime (Python, JavaScript, .NET, ...). Nothing here
 * depends on Qt, the STL, or the editor, so the same module runs in the editor
 * and in the packaged game.
 *
 * A language module is a shared library named by the plugin manifest's
 * "runtimeEntry" field. It exports HP_GetScriptLanguages, which returns the
 * languages it provides. Lua is built into the engine and does not use this API.
 *
 * Every call happens on the gameplay thread. Strings passed to the plugin are
 * borrowed for the duration of the call only.
 */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define HP_SCRIPT_LANGUAGE_EXPORT __declspec(dllexport)
#else
#  define HP_SCRIPT_LANGUAGE_EXPORT __attribute__((visibility("default")))
#endif

#define HP_SCRIPT_LANGUAGE_API_VERSION 1u
#define HP_SCRIPT_LANGUAGES_EXPORT_NAME "HP_GetScriptLanguages"

#ifdef __cplusplus
extern "C" {
#endif

/* Scene entity handle. 0 means "no entity". */
typedef uint64_t HPEntityId;

typedef struct HPVec3 {
    float x;
    float y;
    float z;
} HPVec3;

typedef struct HPVec2 {
    float x;
    float y;
} HPVec2;

typedef enum HPValueType {
    HP_VALUE_NIL = 0,
    HP_VALUE_BOOL = 1,
    HP_VALUE_NUMBER = 2,
    HP_VALUE_STRING = 3,
    HP_VALUE_VEC2 = 4,
    HP_VALUE_VEC3 = 5,
    HP_VALUE_VEC4 = 6
} HPValueType;

/* A script value crossing the language boundary. Only the member matching
   `type` is meaningful. VEC2/VEC3/VEC4 use the first 2/3/4 entries of `vector`. */
typedef struct HPValue {
    uint32_t type;
    int32_t boolean;
    double number;
    const char* string;
    float vector[4];
} HPValue;

typedef struct HPNamedValue {
    const char* name;
    HPValue value;
} HPNamedValue;

/* Result of HPScriptHostAPI.raycast. */
typedef struct HPRaycastHit {
    HPVec3 point;
    HPVec3 normal;
    float distance;
    HPEntityId entity; /* 0 when the hit has no entity. */
} HPRaycastHit;

/* Result of HPScriptHostAPI.meshRaycast: where a ray met a mesh made by
   meshCreate. `section` is the mesh section hit and `triangle` the triangle
   within it (its indices are 3 * triangle .. 3 * triangle + 2 of that
   section's indices); `barycentric` are the weights of its second and third
   corners and `uv` its texture coordinate there. `normal` is the triangle's
   world facing (counter-clockwise front), unit length. */
typedef struct HPMeshHit {
    HPVec3 point;
    HPVec3 normal;
    float distance;
    uint32_t section;
    uint32_t triangle;
    float barycentric[2];
    float uv[2];
} HPMeshHit;

/* Lens of a Camera component. Field of view in degrees. */
typedef struct HPCameraLens {
    float fieldOfView;
    float nearPlane;
    float farPlane;
} HPCameraLens;

typedef enum HPCursorMode {
    HP_CURSOR_NORMAL = 0,  /* Visible and free, for menus. */
    HP_CURSOR_CAPTURED = 1 /* Hidden and locked, for mouse look. */
} HPCursorMode;

typedef enum HPComponentKind {
    HP_COMPONENT_CAMERA = 0,
    HP_COMPONENT_CHARACTER = 1, /* Animated character: animation and sockets. */
    HP_COMPONENT_MESH = 2,
    HP_COMPONENT_CHARACTER_CONTROLLER = 3
} HPComponentKind;

typedef enum HPUIWidgetKind {
    HP_UI_PANEL = 0,
    HP_UI_TEXT = 1,
    HP_UI_BUTTON = 2,
    HP_UI_IMAGE = 3,
    HP_UI_VERTICAL_BOX = 4,
    HP_UI_HORIZONTAL_BOX = 5,
    HP_UI_GRID = 6,
    HP_UI_PATH = 7 /* filled outlines: uiSetPathContours (check structSize); colour from HP_UI_BACKGROUND_COLOR */
} HPUIWidgetKind;

/* What HPScriptHostAPI.uiSet changes, one per Lua UI.set* function, with the
   value type it takes. */
typedef enum HPUIProperty {
    HP_UI_POSITION = 0,          /* VEC2 */
    HP_UI_SIZE = 1,              /* VEC2 */
    HP_UI_VISIBLE = 2,           /* BOOL */
    HP_UI_OPACITY = 3,           /* NUMBER */
    HP_UI_Z_ORDER = 4,           /* NUMBER */
    HP_UI_TEXT_CONTENT = 5,      /* STRING, a Text's text or a Button's label */
    HP_UI_IMAGE_ID = 6,          /* STRING */
    HP_UI_SPACING = 7,           /* NUMBER, boxes */
    HP_UI_GRID_COLUMNS = 8,      /* NUMBER */
    HP_UI_GRID_SPACING = 9,      /* VEC2, horizontal and vertical */
    HP_UI_ENABLED = 10,          /* BOOL */
    HP_UI_PADDING = 11,          /* NUMBER for every side, or VEC4 top, right, bottom, left */
    HP_UI_MARGIN = 12,           /* as HP_UI_PADDING */
    HP_UI_MIN_SIZE = 13,         /* VEC2 */
    HP_UI_MAX_SIZE = 14,         /* VEC2 */
    HP_UI_ANCHOR = 15,           /* STRING: topLeft, topCenter, ..., bottomRight, stretch */
    HP_UI_H_ALIGNMENT = 16,      /* STRING: left, center, right, stretch */
    HP_UI_V_ALIGNMENT = 17,      /* STRING: top, center, bottom, stretch */
    HP_UI_BACKGROUND_COLOR = 18, /* VEC4 r, g, b, a */
    HP_UI_BORDER_COLOR = 19,     /* VEC4 */
    HP_UI_BORDER_WIDTH = 20,     /* NUMBER */
    HP_UI_CORNER_RADIUS = 21,    /* NUMBER */
    HP_UI_TEXT_COLOR = 22,       /* VEC4 */
    HP_UI_FONT_SIZE = 23,        /* NUMBER */
    HP_UI_FONT_BOLD = 24,        /* BOOL */
    HP_UI_FONT_ITALIC = 25,      /* BOOL */
    HP_UI_TEXT_ALIGNMENT = 26,   /* STRING: left, center, right */
    HP_UI_TEXT_SHADOW = 27,      /* BOOL */
    HP_UI_TEXT_SHADOW_COLOR = 28,  /* VEC4 */
    HP_UI_TEXT_SHADOW_OFFSET = 29, /* VEC2 */
    HP_UI_WORD_WRAP = 30,        /* BOOL */
    HP_UI_FOCUSED = 31,          /* BOOL, buttons */
    HP_UI_CHILD_ALIGNMENT = 32,  /* STRING, boxes: left, center, right / top, center, bottom */
    HP_UI_IMAGE_SCALE_MODE = 33, /* STRING: stretch, fit, fill, center */
    HP_UI_IMAGE_TINT = 34,       /* VEC4 */
    HP_UI_FONT_FAMILY = 35,      /* STRING: a family name, or a .ttf/.otf file (absolute, or under the project, its
                                    assets or assets/fonts folder); an engine without it returns 0 */
    HP_UI_LETTER_SPACING = 36    /* NUMBER: extra space after each character in layout units (negative tightens) */
} HPUIProperty;

/* A vertex of a mesh made at runtime (HPScriptHostAPI.meshCreate). Positions
   are in the entity's local space, metres; colour is linear RGB. */
typedef struct HPMeshVertex {
    float position[3];
    float normal[3];
    float color[3];
    float uv[2];
} HPMeshVertex;

/* One material slot of a runtime mesh: triangles (three indices each,
   counter-clockwise front faces) into `vertices`, drawn with the material
   asset at `material` (a .hematerial path, absolute or project relative; NULL
   or empty for the default material). `lightmapUvs` is NULL or two floats
   per vertex, the UV set a material's lightmap is sampled at. */
typedef struct HPMeshSection {
    uint32_t structSize;
    const HPMeshVertex* vertices;
    uint32_t vertexCount;
    const uint32_t* indices;
    uint32_t indexCount;
    const char* material;
    const float* lightmapUvs;
} HPMeshSection;

typedef enum HPLogLevel {
    HP_LOG_INFO = 0,
    HP_LOG_WARNING = 1,
    HP_LOG_ERROR = 2
} HPLogLevel;

/* What an animatable property holds (see animationRegisterProperty). Numeric
   kinds animate with one curve per channel; BOOL and INT change at keys and
   use channel 0. */
typedef enum HPAnimValueKind {
    HP_ANIM_FLOAT = 0,
    HP_ANIM_VEC2 = 1,
    HP_ANIM_VEC3 = 2,
    HP_ANIM_VEC4 = 3,
    HP_ANIM_COLOUR3 = 4,
    HP_ANIM_COLOUR4 = 5,
    HP_ANIM_BOOL = 6,
    HP_ANIM_INT = 7
} HPAnimValueKind;

/* A property a module adds to what animation can key. Strings are copied. */
typedef struct HPAnimatableProperty {
    uint32_t structSize;
    const char* component;   /* the group it is listed under, e.g. "Warp" */
    const char* path;        /* e.g. "factor"; sequences key "Warp.factor" */
    const char* displayName; /* NULL uses path */
    uint32_t kind;           /* an HPAnimValueKind */
    const char* unit;        /* shown beside values ("m", "deg"); NULL for none */
    int32_t hasRange;
    float minimum;
    float maximum;
    /* Fill values[0..channels-1] and return 1, or return 0 when the entity
       does not have the property. */
    int32_t (*get)(void* userData, HPEntityId entity, float values[4]);
    /* Apply values[0..channels-1]; return 1 when applied. */
    int32_t (*set)(void* userData, HPEntityId entity, const float values[4]);
    void* userData;
} HPAnimatableProperty;

/*
 * Engine services a language runtime can call. Functions returning int32_t
 * return 1 on success and 0 when the entity or value does not exist.
 * Rotations are Euler angles in radians, matching TransformComponent.
 *
 * New members are only ever appended. Check structSize before using a member
 * added after the version your plugin was built against.
 */
typedef struct HPScriptHostAPI {
    uint32_t structSize;
    uint32_t apiVersion;
    void* host;

    void (*log)(void* host, uint32_t level, const char* message);

    int32_t (*isEntityValid)(void* host, HPEntityId entity);
    HPEntityId (*findEntity)(void* host, const char* name);
    /* Copies the name into buffer when it fits and returns its length
       including the terminator, so a call with bufferSize 0 sizes the buffer. */
    size_t (*getEntityName)(void* host, HPEntityId entity, char* buffer, size_t bufferSize);

    int32_t (*getPosition)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*setPosition)(void* host, HPEntityId entity, HPVec3 value);
    int32_t (*getRotation)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*setRotation)(void* host, HPEntityId entity, HPVec3 value);
    int32_t (*getScale)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*setScale)(void* host, HPEntityId entity, HPVec3 value);

    /* Named actions and axes from the project's .heinput profile. */
    int32_t (*isActionDown)(void* host, const char* action);
    int32_t (*isActionPressed)(void* host, const char* action);
    int32_t (*isActionReleased)(void* host, const char* action);
    float (*getAxis)(void* host, const char* axis);

    /* Calls a function on the script attached to an entity, whatever language
       it is written in (Lua included). Returns 1 when a script handled it. */
    int32_t (*callEntityFunction)(void* host, HPEntityId entity, const char* function,
                                  const HPValue* args, uint32_t argCount);

    /* Added after the first release: check structSize before use.
       The project folder (the game's content folder when packaged), copied
       with the getEntityName buffer convention. */
    size_t (*getProjectRoot)(void* host, char* buffer, size_t bufferSize);

    /* Everything below was added together, after getProjectRoot: check
       structSize covers the member you use. They mirror the Lua API of the
       same name (see docs/user-guide/lua-api.md); differences are noted. */

    /* Time and application */
    float (*getDeltaTime)(void* host);
    void (*quit)(void* host); /* Closes the game; stops Play in the editor. */

    /* Entities and scene. findEntitiesWithPrefix and findCameras write up to
       `capacity` ids and return how many exist, so a call with capacity 0
       sizes the array. */
    int32_t (*setEntityName)(void* host, HPEntityId entity, const char* name);
    int32_t (*hasComponent)(void* host, HPEntityId entity, uint32_t kind); /* HPComponentKind */
    uint32_t (*findEntitiesWithPrefix)(void* host, const char* prefix, HPEntityId* out, uint32_t capacity);
    /* position and rotationDegrees may be NULL to keep the prefab's own. vars
       override the prefab scripts' Inspector values. Returns 0 on failure. */
    HPEntityId (*instantiatePrefab)(void* host, const char* path, const HPVec3* position,
                                    const HPVec3* rotationDegrees, const HPNamedValue* vars, uint32_t varCount);
    /* Removes the entity (a prefab instance as a whole) once this frame's scripts have run. */
    int32_t (*destroyEntity)(void* host, HPEntityId entity);
    int32_t (*reloadScene)(void* host);
    int32_t (*setMeshVisible)(void* host, HPEntityId entity, int32_t visible);
    int32_t (*isMeshVisible)(void* host, HPEntityId entity);

    /* Raw input. Keys use the names Lua's Input.isKeyPressed takes ("w",
       "space", "left_shift", ...); mouse buttons are 0 left, 1 right, 2 middle. */
    int32_t (*isKeyDown)(void* host, const char* key);
    int32_t (*isMouseButtonDown)(void* host, int32_t button);
    HPVec2 (*getMousePosition)(void* host);
    HPVec2 (*getMouseDelta)(void* host);
    HPVec2 (*getScrollDelta)(void* host);
    int32_t (*isGamepadConnected)(void* host);
    void (*setCursorMode)(void* host, uint32_t mode); /* HPCursorMode */
    uint32_t (*getCursorMode)(void* host);

    /* The script view camera (Lua's Camera table). Rotation is pitch, yaw,
       roll in radians. */
    void (*viewCameraSetActive)(void* host, int32_t active);
    int32_t (*viewCameraIsActive)(void* host);
    void (*viewCameraSetPosition)(void* host, HPVec3 position);
    HPVec3 (*viewCameraGetPosition)(void* host);
    void (*viewCameraSetRotation)(void* host, HPVec3 radians);
    HPVec3 (*viewCameraGetRotation)(void* host);
    void (*viewCameraTranslate)(void* host, HPVec3 delta);

    /* Camera components. Making one active makes every other inactive. */
    uint32_t (*findCameras)(void* host, HPEntityId* out, uint32_t capacity);
    HPEntityId (*getActiveCamera)(void* host); /* The active camera, else the first, else 0. */
    int32_t (*setCameraActive)(void* host, HPEntityId camera, int32_t active);
    int32_t (*isCameraActive)(void* host, HPEntityId camera);
    int32_t (*getCameraLens)(void* host, HPEntityId camera, HPCameraLens* out);
    int32_t (*setCameraLens)(void* host, HPEntityId camera, const HPCameraLens* lens);

    /* Physics bodies. `activate` wakes a sleeping body (Lua's default is 1).
       raycast ignores `ignore` (pass 0 for none) and returns 1 on a hit; a bad
       layer name returns 0 with a message in `error`. */
    int32_t (*isPhysicsAvailable)(void* host);
    int32_t (*hasBody)(void* host, HPEntityId entity);
    int32_t (*getLinearVelocity)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*setLinearVelocity)(void* host, HPEntityId entity, HPVec3 velocity, int32_t activate);
    int32_t (*setAngularVelocity)(void* host, HPEntityId entity, HPVec3 velocity, int32_t activate);
    int32_t (*setBodyRotation)(void* host, HPEntityId entity, HPVec3 radians, int32_t activate);
    int32_t (*raycast)(void* host, HPEntityId ignore, HPVec3 origin, HPVec3 direction, float maxDistance,
                       const char* layer, int32_t ignoreSensors, HPRaycastHit* out, char* error, size_t errorSize);
    int32_t (*physicsIsGrounded)(void* host, HPEntityId entity);
    int32_t (*physicsMove)(void* host, HPEntityId entity, float x, float z, float speed);
    int32_t (*physicsJump)(void* host, HPEntityId entity, float speed);

    /* Character controllers. getGroundState copies with the getEntityName convention. */
    int32_t (*characterMove)(void* host, HPEntityId entity, float worldX, float worldZ);
    int32_t (*characterJump)(void* host, HPEntityId entity);
    int32_t (*characterSetCrouched)(void* host, HPEntityId entity, int32_t crouched);
    int32_t (*characterIsCrouched)(void* host, HPEntityId entity);
    int32_t (*characterIsStandBlocked)(void* host, HPEntityId entity);
    int32_t (*characterIsGrounded)(void* host, HPEntityId entity);
    size_t (*characterGetGroundState)(void* host, HPEntityId entity, char* buffer, size_t bufferSize);
    int32_t (*characterGetVelocity)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*characterGetGroundNormal)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*characterGetGroundVelocity)(void* host, HPEntityId entity, HPVec3* out);
    int32_t (*characterSetSpeedMultiplier)(void* host, HPEntityId entity, float multiplier);
    float (*characterGetSpeedMultiplier)(void* host, HPEntityId entity);
    int32_t (*characterTeleport)(void* host, HPEntityId entity, HPVec3 position);
    int32_t (*characterSetFacingYaw)(void* host, HPEntityId entity, float radians);

    /* Animated characters. A NULL clip means "whatever is playing". Sockets
       are in world space, or character space when worldSpace is 0; rotation
       is Euler radians. */
    int32_t (*animationPlay)(void* host, HPEntityId entity, const char* clip);
    int32_t (*animationCrossFade)(void* host, HPEntityId entity, const char* clip, float seconds);
    int32_t (*animationPause)(void* host, HPEntityId entity);
    int32_t (*animationResume)(void* host, HPEntityId entity);
    int32_t (*animationStop)(void* host, HPEntityId entity);
    int32_t (*animationSetSpeed)(void* host, HPEntityId entity, float speed);
    int32_t (*animationIsPlaying)(void* host, HPEntityId entity, const char* clip);
    size_t (*animationGetCurrent)(void* host, HPEntityId entity, char* buffer, size_t bufferSize);
    float (*animationGetTime)(void* host, HPEntityId entity);
    float (*animationGetDuration)(void* host, HPEntityId entity, const char* clip);
    int32_t (*getSocket)(void* host, HPEntityId entity, const char* socket, int32_t worldSpace,
                         HPVec3* position, HPVec3* rotation);

    /* Audio. Handles are 0 when a sound failed to start. */
    int32_t (*isAudioAvailable)(void* host);
    uint32_t (*audioPlay)(void* host, const char* path, int32_t loop, float volume);
    int32_t (*audioStop)(void* host, uint32_t sound);
    int32_t (*audioPause)(void* host, uint32_t sound);
    int32_t (*audioResume)(void* host, uint32_t sound);
    int32_t (*audioSetVolume)(void* host, uint32_t sound, float volume);
    int32_t (*audioIsPlaying)(void* host, uint32_t sound);
    void (*audioStopAll)(void* host);

    /* Game UI (Lua's UI, display and destroy tables). Screens and widgets are
       handles shared with Lua, so either language can change a widget the
       other made; 0 means none. uiDisplay and uiLoad write a message into
       `error` when they return 0. uiDestroy with screen 0 destroys the most
       recently displayed one. Style fields use the names of Lua's style
       tables (backgroundColor, fontSize, padding, textShadowOffset, ...),
       with colours as VEC4 and enums as strings; buttonState is NULL for
       UI.setStyle, or normal, hovered, pressed, focused or disabled. */
    int32_t (*uiIsAvailable)(void* host);
    uint32_t (*uiDisplay)(void* host, const char* path, char* error, size_t errorSize);
    int32_t (*uiDestroy)(void* host, uint32_t screen);
    void (*uiDestroyAll)(void* host);
    uint32_t (*uiLoad)(void* host, const char* path, char* error, size_t errorSize);
    uint32_t (*uiGetWidget)(void* host, uint32_t screen, const char* id);
    uint32_t (*uiCreateScreen)(void* host, const char* name);
    uint32_t (*uiCreateSimpleMenu)(void* host);
    uint32_t (*uiGetRoot)(void* host, uint32_t screen);
    /* text is a Text's text, a Button's label or an Image's image id. */
    uint32_t (*uiCreateWidget)(void* host, uint32_t parent, uint32_t kind, const char* text); /* HPUIWidgetKind */
    void (*uiClearScreens)(void* host);
    uint32_t (*uiGetScreenCount)(void* host);
    int32_t (*uiSetScreenVisible)(void* host, const char* name, int32_t visible);
    int32_t (*uiSetScreenActive)(void* host, const char* name, int32_t active);
    int32_t (*uiSetViewportSize)(void* host, float width, float height);
    uint32_t (*uiGetDrawCommandCount)(void* host);
    int32_t (*uiSet)(void* host, uint32_t widget, uint32_t property, const HPValue* value); /* HPUIProperty */
    int32_t (*uiSetStyle)(void* host, uint32_t widget, const char* buttonState, const HPNamedValue* fields,
                          uint32_t fieldCount);
    int32_t (*uiRegisterThemeStyle)(void* host, const char* name, const HPNamedValue* fields, uint32_t fieldCount);
    int32_t (*uiApplyThemeStyle)(void* host, uint32_t widget, const char* name);
    /* HP_CURSOR_NORMAL frees the mouse for menus (Lua's CursorMode.UI);
       HP_CURSOR_CAPTURED gives it back to the game (CursorMode.Game). */
    int32_t (*uiSetCursorMode)(void* host, uint32_t mode);
    uint32_t (*uiGetCursorMode)(void* host);
    /* Clicking the button runs `function` on the entity's script, in whatever
       language it is written; hovering runs it with one BOOL, true on enter. */
    int32_t (*uiSetOnClick)(void* host, uint32_t widget, HPEntityId entity, const char* function);
    int32_t (*uiSetOnHover)(void* host, uint32_t widget, HPEntityId entity, const char* function);

    /* Like callEntityFunction, but reaches the entity's character controller
       script (Lua's entity:CallController). */
    int32_t (*callControllerFunction)(void* host, HPEntityId entity, const char* function,
                                      const HPValue* args, uint32_t argCount);

    /* Read only archives (ZIP and PK3), added with game modules: check
       structSize. Mounted archives share one virtual namespace that ignores
       case; when two hold the same path the later mount wins. Mounts last
       until play stops. archiveMount and archiveReadFile return 1, or 0 with a
       message in `error`. archiveFileName copies the index'th virtual path
       (sorted) with the getEntityName convention. archiveReadFile hands the
       whole file to `sink` once; the bytes are valid only during that call. */
    int32_t (*archiveMount)(void* host, const char* path, char* error, size_t errorSize);
    uint32_t (*archiveFileCount)(void* host);
    size_t (*archiveFileName)(void* host, uint32_t index, char* buffer, size_t bufferSize);
    int32_t (*archiveReadFile)(void* host, const char* virtualPath,
                               void (*sink)(void* user, const void* data, size_t size), void* user,
                               char* error, size_t errorSize);

    /* Runtime meshes, added with game modules: check structSize. meshCreate
       makes an entity named `name` at the origin that draws the sections, one
       material slot each, and returns it, or 0 with a message in `error`. The
       mesh's GPU buffers are freed when play stops. */
    HPEntityId (*meshCreate)(void* host, const char* name, const HPMeshSection* sections, uint32_t sectionCount,
                             char* error, size_t errorSize);

    /* Static collision for an entity, added with game modules: check
       structSize. Each convex hull is hullSizes[i] points (x, y, z in the
       entity's local space, metres) taken in turn from `points`, and becomes a
       static collider child of the entity on the World layer, so it moves
       with the entity. Returns 1, or 0 with a message in `error` and nothing
       added. */
    int32_t (*colliderAddConvexHulls)(void* host, HPEntityId entity, const float* points, const uint32_t* hullSizes,
                                      uint32_t hullCount, char* error, size_t errorSize);

    /* Replaces the geometry of a mesh made by meshCreate, for vertex animation:
       check structSize. The sections must keep the mesh's section count. A
       section with a material replaces that slot's (a talking face's
       texture); a NULL material keeps it. Returns 1, or 0 with a message in
       `error` and the mesh unchanged. */
    int32_t (*meshUpdate)(void* host, HPEntityId entity, const HPMeshSection* sections, uint32_t sectionCount,
                          char* error, size_t errorSize);

    /* Makes a mesh made by meshCreate a first-person view model, or an
       ordinary mesh again: check structSize. A view model's position,
       rotation and scale are in the view's frame (+X forward, +Y up, +Z
       right, metres): it becomes a child of the active camera, or, when no
       entity has a camera, sits in the frame of the view camera the module
       drives. In play it draws in front of the world and casts no shadows.
       Returns 1, or 0 with a message in `error` and the mesh unchanged when
       meshCreate did not make it. */
    int32_t (*meshSetViewModel)(void* host, HPEntityId entity, int32_t viewModel, char* error, size_t errorSize);

    /* The text typed this frame, UTF-8 without control characters, for text
       entry such as a console: check structSize. Copies with the
       getEntityName convention; empty when nothing was typed. Keys such as
       Backspace and Enter are read with isKeyDown. */
    size_t (*getTypedText)(void* host, char* buffer, size_t bufferSize);

    /* Video playback (cutscenes): check structSize. videoPlay starts a video
       file (absolute, or relative to the project root) with its sound; each
       new frame becomes the image `imageId`, which any UI image showing that
       image id draws. Returns a handle, or 0 with a message in `error` when
       it cannot play (no backend on this platform, a missing file). Call
       videoUpdate every frame while it plays: it hands over new frames and
       returns 0 once the video has ended or failed. videoStop stops it and
       frees the handle and its image; call it for an ended video too. All
       videos stop when the simulation stops. */
    uint32_t (*videoPlay)(void* host, const char* path, const char* imageId, float volume, char* error, size_t errorSize);
    int32_t (*videoUpdate)(void* host, uint32_t video);
    void (*videoStop)(void* host, uint32_t video);

    /* An entity's Key Values component: check structSize. Copies its pairs
       in order as key, NUL, value, NUL, ..., then one more NUL, and returns
       the size that takes, so a call with bufferSize 0 sizes the buffer.
       Returns 0 when the entity has no Key Values component. */
    size_t (*getKeyValues)(void* host, HPEntityId entity, char* buffer, size_t bufferSize);

    /* How loud a sound from audioPlay is where it is playing now, 0 to 1 (the
       peak of 20 ms of its file around the playback position), such as for a
       talking character's lip flaps: check structSize. 0 when it is not
       playing. */
    float (*audioGetLevel)(void* host, uint32_t sound);

    /* The game UI's size in layout units (1080 tall in games, as wide as the
       window's shape makes it), for laying a UI out by aspect ratio: check
       structSize. Returns 0 and leaves both alone when there is no UI. */
    int32_t (*uiGetLayoutSize)(void* host, float* width, float* height);

    /* The mouse in the game UI's layout units (the units uiSet positions
       widgets in), for menus a module draws and hit tests itself: check
       structSize. Returns 0 and leaves both alone when there is no UI. */
    int32_t (*uiGetMousePosition)(void* host, float* x, float* y);

    /* The view camera's vertical field of view in degrees, for a module
       that drives the view camera with no Camera entity (where getCameraLens
       has no lens to change): check structSize. Get returns 0 without one. */
    void (*viewCameraSetFieldOfView)(void* host, float degrees);
    float (*viewCameraGetFieldOfView)(void* host);

    /* Render targets: check structSize. renderTargetSet asks for an
       off-screen image of width x height, drawn every frame from a camera at
       `eye` looking at `target` (engine units, +Y up) with a vertical field of
       view in degrees, over a transparent background, with only the meshes
       sent to it. The UI shows it wherever an Image widget's image id is
       `imageId` (one frame behind the world). Width or height 0 removes it.
       meshSetRenderTarget sends a mesh made by meshCreate to the target
       `imageId` (drawn there unlit, and no longer in the view), or back to the
       view with NULL or "". Both return 1, or 0 with nothing changed. */
    int32_t (*renderTargetSet)(void* host, const char* imageId, uint32_t width, uint32_t height, HPVec3 eye,
                               HPVec3 target, float fovDegrees);
    int32_t (*meshSetRenderTarget)(void* host, HPEntityId entity, const char* imageId);
    /* Appended; check structSize. meshSetBackfaceCulling: a mesh made by meshCreate drawn with its back faces culled
       (1) or both sides (0, the default), as id Tech 3 culls every surface whose shader does not say "cull none".
       Returns 1, or 0 with nothing changed. */
    int32_t (*meshSetBackfaceCulling)(void* host, HPEntityId entity, int32_t cull);
    /* Appended; check structSize. 3D sound for a module that keeps its own view. audioSetPosition makes a sound from
       audioPlay 3D at `position` (metres): louder near it, panned to its side, duller far off, full volume inside
       minDistance and silent at maxDistance (0 or less keeps the sound's own). Its volume still scales the result.
       audioSetListener puts the ears at `position` facing `forward` with `up`; an active Camera entity moves them
       back each frame. Both return 1, or 0 with nothing changed. */
    int32_t (*audioSetPosition)(void* host, uint32_t sound, HPVec3 position, float minDistance, float maxDistance);
    int32_t (*audioSetListener)(void* host, HPVec3 position, HPVec3 forward, HPVec3 up);
    /* Appended; check structSize. Engine physics for a module that keeps its own collision. colliderAddMesh gives
       `owner` one static triangle-mesh collider (vertexCount points, x, y, z in the owner's local space, metres;
       three indices per triangle), a child on the World layer that goes with it, as colliderAddConvexHulls does:
       one body for a whole level rather than one per hull. bodyCreateSphere makes an entity with a dynamic sphere
       body at `position` moving at `velocity` (metres, m/s), with its mass (kg), bounce (restitution, 0 to 1) and
       friction; it simulates from the next physics step and destroyEntity removes it. Read it back with getPosition,
       getRotation and getLinearVelocity. colliderAddMesh returns 1 and bodyCreateSphere the entity, or 0 with a
       message in `error` and nothing made. */
    int32_t (*colliderAddMesh)(void* host, HPEntityId owner, const float* positions, uint32_t vertexCount,
                               const uint32_t* indices, uint32_t indexCount, char* error, size_t errorSize);
    HPEntityId (*bodyCreateSphere)(void* host, const char* name, HPVec3 position, HPVec3 velocity, float radius,
                                   float mass, float restitution, float friction, char* error, size_t errorSize);
    /* Appended; check structSize. Asks for a picture of the next finished frame (the view with its UI) as a PNG at
       `path` (UTF-8; its folder is made), scaled down to at most maxWidth pixels across (0 keeps its size): a save
       game's thumbnail. It is written a frame or two later; nothing is written without a window. Returns 1 when
       asked, 0 for no path. */
    int32_t (*screenshotSave)(void* host, const char* path, uint32_t maxWidth);
    /* Appended; check structSize. An entity's Timeline component (keyed transforms, character clips, script events
       and particle triggers, made in the editor's Timeline panel). timelinePlay plays it from `fromSeconds`, firing
       the keys at that time too; timelineStop stops it where it is. Both return 1, or 0 without a timeline.
       timelineGetTime returns its time in seconds, or -1 without a timeline; timelineIsPlaying 1 while it plays.
       Event keys call the named function, with no arguments, on the target entity's script. */
    int32_t (*timelinePlay)(void* host, HPEntityId entity, float fromSeconds);
    int32_t (*timelineStop)(void* host, HPEntityId entity);
    float (*timelineGetTime)(void* host, HPEntityId entity);
    int32_t (*timelineIsPlaying)(void* host, HPEntityId entity);
    /* Appended; check structSize. A point light a module drives itself, such as a blast's flash: makes `entity` (0
       for a new entity named `name`) a shadowless point light at `position` (metres) of linear `color` times
       `intensity`, fading to nothing at `range` metres. Unlike a scene's lights it also brightens lightmapped and
       layered surfaces, as id Tech 3's dynamic lights add onto the baked light. Intensity 0 or less switches it off
       (cheapest for a light kept for reuse). Returns the light's entity, or 0 with nothing made; destroyEntity
       removes it. */
    HPEntityId (*lightSetPoint)(void* host, HPEntityId entity, const char* name, HPVec3 position, HPVec3 color,
                                float intensity, float range);
    /* Appended; check structSize. Adds a property sequences and timelines can animate, beside the engine's own
       (Transform, Light, Camera, Material and others). get and set are called on the gameplay thread until the play
       session ends, when the property is removed again. Returns 1, or 0 when the property is malformed or its
       component and path are already defined. */
    int32_t (*animationRegisterProperty)(void* host, const HPAnimatableProperty* property);
    /* Appended; check structSize. Controls a playing timeline (HPTimelineAction): pause and resume it, seek it to
       `seconds` without firing the keys between, or skip it (it ends as watching would: essential events fire, its
       skip or next scene loads). HP_TIMELINE_CINEMATIC_ACTIVE ignores `entity` and returns 1 while a cinematic
       holds the screen. Returns 1, or 0 without a timeline. */
    int32_t (*timelineControl)(void* host, HPEntityId entity, uint32_t action, float seconds);
    /* Appended; check structSize. Opens the engine's graphics settings screen (visual quality, resolution and
       upscaler) over the game; the player closes it with Close, Escape or a pad's B. Does nothing where the host
       has no such screen (the editor). */
    void (*graphicsOpenSettings)(void* host);
    /* Appended; check structSize. Decodes an image file held in memory to RGBA8 (rows top to bottom) and hands the
       pixels to `sink` once, valid only during the call: CRN (crunch), DDS (BC1 to BC5, BC7, 32-bit RGBA or BGRA) or
       PNG, JPEG, TGA, BMP, PSD and GIF, recognised by signature. Only the top level of a mipmapped or cube file is
       decoded, and channels come out as stored (a swizzled format is not unswizzled; BC4 is grey, BC5 has blue 0).
       Returns 1, or 0 with a message for an unsupported or damaged file. */
    int32_t (*imageDecode)(void* host, const void* data, size_t size,
                           void (*sink)(void* user, uint32_t width, uint32_t height, const uint8_t* rgba), void* user,
                           char* error, size_t errorSize);
    /* Appended; check structSize. Replaces the outlines of an HP_UI_PATH widget and triangulates them once: contour
       i is contourSizes[i] points, read in order from `points` as x, y pairs in the widget's local layout units (0, 0
       is its top-left corner). Each contour is a simple polygon (concave allowed, either winding) filled with the
       widget's background colour and antialiased; contours do not cut holes in each other unless uiSetPathFillRule
       says so. Returns 1, or 0 with nothing changed when `widget` is not a path. */
    int32_t (*uiSetPathContours)(void* host, uint32_t widget, const float* points, const uint32_t* contourSizes,
                                 uint32_t contourCount);
    /* Appended; check structSize. UI drawn into a render target. uiScreenSetRenderTarget draws `screen` off-screen
       into the render target `imageId`, width x height pixels (1 to 4096) laid out one layout unit per pixel, instead
       of onto the view; it takes no mouse input there. An Image widget whose image id is `imageId` shows it, and so
       does a material whose base colour or emissive texture path is `imageId` (colours premultiplied by alpha, so
       transparent parts are black). everyFrame 1 redraws it every frame; 0 draws it at the next update and again
       after each call, for a picture that changes rarely. NULL or "" puts the screen back on the view. Returns 1, or
       0 with nothing changed.
       renderTargetSave writes a render target's picture as a PNG at `path` (UTF-8; its folder is made), with its
       transparency, once a frame has drawn it: a frame or two later. Returns 1 when asked, 0 for no such target.
       renderTargetReadPixels asks for a render target's pixels and returns 0 until they are back (call it again on a
       later frame), then 1 with width * height * 4 bytes copied into `rgba`: RGBA8, rows top to bottom, straight
       alpha, sRGB colours. It returns -1 for no such target, or with *width and *height set when rgbaSize is too
       small (the pixels are kept for the next call). Each call after a 1 asks for a new picture. */
    int32_t (*uiScreenSetRenderTarget)(void* host, uint32_t screen, const char* imageId, uint32_t width,
                                       uint32_t height, int32_t everyFrame);
    int32_t (*renderTargetSave)(void* host, const char* imageId, const char* path);
    int32_t (*renderTargetReadPixels)(void* host, const char* imageId, uint8_t* rgba, size_t rgbaSize,
                                      uint32_t* width, uint32_t* height);
    /* Appended; check structSize. Picking. viewRay writes the world ray (engine units, unit-length direction,
       starting on the near plane) through the point (x, y) of the view in layout units, as uiGetMousePosition
       gives them, from the camera the view is drawn with this frame. Returns 1, or 0 with nothing written when there
       is no view.
       meshRaycast finds the closest hit along origin + t * direction (t in (0, maxDistance], direction normalised
       first) on the triangles of a mesh made by meshCreate, at its entity's world transform, whether or not it is
       visible, both sides of each triangle. The first call after meshCreate or meshUpdate builds a search structure
       over the mesh's triangles; the engine keeps a copy of their positions and texture coordinates for this,
       about 60 bytes a triangle. Returns 1 with `out` filled, or 0 for a miss, a zero direction or an entity
       meshCreate did not make. */
    int32_t (*viewRay)(void* host, float x, float y, HPVec3* origin, HPVec3* direction);
    int32_t (*meshRaycast)(void* host, HPEntityId entity, HPVec3 origin, HPVec3 direction, float maxDistance,
                           HPMeshHit* out);
    /* Appended; check structSize. How an HP_UI_PATH widget's contours fill, as SVG's fill-rule: "nonzero" or
       "evenodd" let a contour inside another cut a hole (a ring, a dial; one inside the hole fills again), with
       contours that nest but don't cross; "union", the default, fills every contour on its own. The contours set
       are triangulated again now. Returns 1, or 0 with nothing changed for another name or a widget that isn't a
       path. */
    int32_t (*uiSetPathFillRule)(void* host, uint32_t widget, const char* rule);
} HPScriptHostAPI;

typedef enum HPTimelineAction {
    HP_TIMELINE_PAUSE = 0,
    HP_TIMELINE_RESUME = 1,
    HP_TIMELINE_SEEK = 2,
    HP_TIMELINE_SKIP = 3,
    HP_TIMELINE_CINEMATIC_ACTIVE = 4
} HPTimelineAction;

/* Describes the script a runtime is asked to load for one entity: its Script
   component's, or the character controller script of its Character
   component, which runs the same way. */
typedef struct HPScriptInstanceInfo {
    HPEntityId entity;
    const char* scriptPath;   /* As authored, e.g. "assets/scripts/player.py". */
    const char* resolvedPath; /* Absolute path of the file on disk. */
    const HPNamedValue* variables; /* Per-entity values set in the inspector. */
    uint32_t variableCount;
} HPScriptInstanceInfo;

typedef enum HPContactKind {
    HP_CONTACT_TRIGGER_ENTER = 0,
    HP_CONTACT_TRIGGER_STAY = 1,
    HP_CONTACT_TRIGGER_EXIT = 2,
    HP_CONTACT_COLLISION_ENTER = 3,
    HP_CONTACT_COLLISION_STAY = 4,
    HP_CONTACT_COLLISION_EXIT = 5
} HPContactKind;

typedef struct HPContactEvent {
    uint32_t kind;     /* HPContactKind */
    HPEntityId other;  /* 0 when the other entity no longer exists. */
    int32_t hasContact; /* When 0 the contact members below are unset. */
    HPVec3 point;
    HPVec3 normal;
    HPVec3 relativeVelocity;
    float penetration;
} HPContactEvent;

typedef void (*HPFieldCallback)(void* user, const char* name, HPValue defaultValue);

/* Colour roles for editor syntax highlighting; the editor theme picks the colours. */
typedef enum HPSyntaxStyle {
    HP_SYNTAX_KEYWORD = 0,
    HP_SYNTAX_TYPE = 1,
    HP_SYNTAX_FUNCTION = 2,
    HP_SYNTAX_STRING = 3,
    HP_SYNTAX_NUMBER = 4,
    HP_SYNTAX_COMMENT = 5
} HPSyntaxStyle;

/* Patterns are Perl-compatible regular expressions (PCRE2) matched within one
   line. The editor scans each line left to right: the earliest match wins, a
   tie goes to the rule listed first, and scanning resumes after the match. */
typedef struct HPSyntaxRule {
    uint32_t style; /* HPSyntaxStyle */
    const char* pattern;
} HPSyntaxRule;

/* A span that can cross lines, such as a block comment or long string. */
typedef struct HPSyntaxBlock {
    uint32_t style; /* HPSyntaxStyle */
    const char* startPattern;
    const char* endPattern;
} HPSyntaxBlock;

typedef enum HPCompletionKind {
    HP_COMPLETION_KEYWORD = 0,
    HP_COMPLETION_FUNCTION = 1,
    HP_COMPLETION_VARIABLE = 2,
    HP_COMPLETION_FIELD = 3,
    HP_COMPLETION_TYPE = 4
} HPCompletionKind;

/* One suggestion. `detail` (may be NULL) is shown beside the label. */
typedef void (*HPCompletionCallback)(void* user, const char* label, uint32_t kind, const char* detail);

typedef struct HPSyntax {
    const HPSyntaxRule* rules;
    uint32_t ruleCount;
    const HPSyntaxBlock* blocks;
    uint32_t blockCount;
    /* Inserted by the editor's Toggle Comment (Ctrl+/), e.g. "#". NULL disables it. */
    const char* lineComment;
} HPSyntax;

/*
 * One scripting language. Required members: id, displayName, extensions,
 * createRuntime, destroyRuntime, createInstance and destroyInstance. Every
 * other callback may be NULL.
 */
typedef struct HPScriptLanguage {
    uint32_t structSize;
    uint32_t apiVersion;
    const char* id;          /* Stable lowercase id, e.g. "python". */
    const char* displayName; /* e.g. "Python". */
    const char* extensions;  /* Semicolon-separated, e.g. ".py;.pyw". */

    /* Called when play starts and the first script in this language needs to
       run. `host` stays valid until destroyRuntime. */
    void* (*createRuntime)(const HPScriptHostAPI* host);
    void (*destroyRuntime)(void* runtime);

    /* Loads a script for one entity. Return NULL and write a message into
       `error` on failure. Called again after the file changes on disk. */
    void* (*createInstance)(void* runtime, const HPScriptInstanceInfo* info,
                            char* error, size_t errorSize);
    /* Run the script's own teardown (for example onDestroy) here. */
    void (*destroyInstance)(void* runtime, void* instance);

    void (*awake)(void* runtime, void* instance);
    void (*update)(void* runtime, void* instance, float deltaSeconds);
    void (*lateUpdate)(void* runtime, void* instance, float deltaSeconds);
    void (*contact)(void* runtime, void* instance, const HPContactEvent* event);
    /* Returns 1 when the script defines `function` and it ran. */
    int32_t (*call)(void* runtime, void* instance, const char* function,
                    const HPValue* args, uint32_t argCount);

    /* Lists the inspector-editable fields of a script file and their default
       values, without a runtime. Return 0 when the file cannot be read. */
    int32_t (*describeFields)(const char* resolvedPath, HPFieldCallback callback, void* user);

    /* Added after the first release: read only when structSize covers it.
       Highlighting for the editor's code editor; NULL shows plain text. */
    const HPSyntax* syntax;

    /* Editor language services, read only when structSize covers them. Both
       get the whole unsaved file in `source`; `line` and `column` are 1-based,
       column counted in bytes of that line's UTF-8 text. */

    /* Suggestions for the cursor position. The editor filters them by the
       word being typed, so return every candidate. Return 0 for none. */
    int32_t (*complete)(const char* path, const char* source, uint32_t line, uint32_t column,
                        HPCompletionCallback callback, void* user);
    /* Plain-text documentation for the symbol under the position, written into
       `buffer`. Returns the length including the terminator (0 for nothing),
       so a call with bufferSize 0 sizes the buffer. */
    size_t (*hover)(const char* path, const char* source, uint32_t line, uint32_t column,
                    char* buffer, size_t bufferSize);

    /* Packaging, read only when structSize covers it. Called once for every
       file of this language a package contains (project scripts and enabled
       plugins' content), with absolute paths, before the package is
       committed. scriptPath is the staged copy inside packageRoot, which
       becomes the game's project root, so prepare that copy; projectRoot is
       the project being packaged, for caches. Write whatever the script needs
       at runtime (for example compiled code) under packageRoot. Return 0 and
       write a message into `error` to fail the build. */
    int32_t (*packageScript)(const char* projectRoot, const char* scriptPath, const char* packageRoot,
                             char* error, size_t errorSize);

    /* Contents of a new script made from the Content Browser, read only when
       structSize covers it; NULL leaves the language out of the menu. Every
       "$NAME" becomes the name the user typed, which is a valid identifier. */
    const char* newScriptTemplate;

    /* Read only when structSize covers it. A character's non-looping clip
       finished this frame (Lua's onAnimationFinished); `clip` is its id. */
    void (*animationFinished)(void* runtime, void* instance, const char* clip);
} HPScriptLanguage;

/* Signature of the HP_GetScriptLanguages export. Return NULL when
   hostApiVersion is not supported. */
typedef const HPScriptLanguage* const* (*HPGetScriptLanguagesFn)(uint32_t hostApiVersion,
                                                                 uint32_t* count);

#ifdef __cplusplus
}
#endif
