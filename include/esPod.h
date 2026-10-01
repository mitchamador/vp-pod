#pragma once

#ifdef ARDUINO
#include "Arduino.h"
#else
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdint.h>
#include "esp_types.h"
typedef uint8_t byte;
#endif

#include "esPod_conf.h"

#include "L0x00.h"
#include "L0x03.h"
#include "L0x04.h"
#include "esPod_utils.h"
#include "IUart.h"
#include "platform.h"
#include "IBluetoothPlaybackSource.h"
#include "IBluetoothSourceEvents.h"
#include "SettingsKeys.h"

#ifndef IPOD_TAG
#define IPOD_TAG "esPod"
#endif

constexpr uint32_t INVALID_TIMESTAMP = UINT32_MAX;
constexpr uint32_t INVALID_TRACK_NUM = UINT32_MAX;

enum class SeekMode : uint8_t
{
    VolumeClick,
    FastForwardRewindClick,
    FastForwardRewindPressHoldRelease,
    MaxMode // sentinel, not a real mode, should remain last
};

// Keep in sync with the last SeekMode value above - used by
// esPod::cycleSeekMode() to wrap back around to the first mode.
constexpr uint8_t SEEK_MODE_COUNT = static_cast<uint8_t>(SeekMode::MaxMode);

enum class EspodState : uint8_t
{
    Disabled,
    Suspended,
    Enabled
};

// TimerCallbackMessage.targetLingo values 0x00/0x03/0x04/0x27/0x29 are real
// iAP lingo IDs pulled off the wire; 0xFE is reserved for esPod-internal
// state-machine events (never sent over UART) so they can be marshalled
// through the same _timerQueue/_timerTask plumbing as the ack timers,
// out of the FreeRTOS Timer Service task context.
#define INTERNAL_LINGO 0xFE
#define INTERNAL_EVT_SUSPEND_TIMEOUT 0x01
#define INTERNAL_EVT_REENABLE_SETTLE 0x02

class IUart;

class esPod : public IBluetoothSourceEvents
{
    friend class L0x00;
    friend class L0x03;
    friend class L0x04;

public:
    // State variables
    bool extendedInterfaceModeActive = false;

    // Metadata variables
#if TOTAL_NUM_TRACKS == 3
    char fixedPrevTrackTitle[255] = "prev";
    char fixedTrackTitle[255] = "audio track";
    char fixedNextTrackTitle[255] = "next";
    char fixedEmptyTrackTitle[255] = " ";
    char fixedPlaylist[255] = "now playing";

    char fixedAlbumName[255] = "album";
    char fixedTrackGenre[255] = "genre";
    char fixedArtistName[255] = "artist";
    char fixedComposer[255] = "composer";
#endif

    char trackTitle[255] = "title";
    char albumName[255] = "album";
    char artistName[255] = "artist";
#if TOTAL_NUM_TRACKS != 3
    char prevTrackTitle[255] = " ";
    char prevAlbumName[255] = " ";
    char prevArtistName[255] = " ";
#endif
    char trackGenre[255] = "genre";
    char playList[255] = "spotify";
    char composer[255] = "composer";
    uint32_t trackDuration = 1; // Track duration in ms
#if TOTAL_NUM_TRACKS != 3
    uint32_t prevTrackDuration = 1;
#endif
    uint32_t playPosition = 0; // Current playing position of the track in ms
    uint32_t lastPlayPosition = UINT32_MAX; // Last notified playing position of the track in ms

    // Playback Engine
    byte playStatus = PB_STATE_PAUSED;            // Current state of the PBEngine
    byte playStatusNotificationState = NOTIF_OFF; // Current state of the Notifications engine
    byte trackChangeAckPending = 0x00;            // Indicate there is a pending track change.
    uint32_t trackChangeTimestamp = 0;            // Trigger for the last track change request. Time outs the pending track change.
    byte repeatStatus = 0x00;                     // 00 Repeat off, 01 One track, 02 All tracks

    // TrackList variables
#if TOTAL_NUM_TRACKS != 3
    uint32_t currentTrackIndex = 0;
    uint32_t prevTrackIndex = TOTAL_NUM_TRACKS - 1; // Starts at the end of the tracklist
#else
    uint32_t currentTrackIndex = INVALID_TRACK_NUM;
    uint32_t pendingTrackIndex = INVALID_TRACK_NUM;
#endif

    const uint32_t totalNumberTracks = TOTAL_NUM_TRACKS;
#if TOTAL_NUM_TRACKS != 3
    uint32_t trackList[TOTAL_NUM_TRACKS] = {0};
    uint32_t trackListPosition = INVALID_TRACK_NUM; // Locator for the position of the track ID in the TrackList (of IDS)
#else
    uint32_t trackChangeCompletedTimestamp = INVALID_TIMESTAMP;
    uint32_t pendingSetCurrentPlayingTrackTimestamp = INVALID_TIMESTAMP;
#endif

    bool _usePeerName = USE_PEER_NAME_DEFAULT;
    const char *_peer_name = nullptr;

    // Runtime seek mode (see SEEK_MODE_DEFAULT/SHUFFLE_TOGGLE_WINDOW_MS
    // in esPod_conf.h) - the hidden double-shuffle-toggle gesture that
    // flips it, and shuffleStatus itself, are now private (see below) -
    // setShuffle() is the only way in from outside esPod.
    SeekMode _seekMode = SEEK_MODE_DEFAULT;

    uint16_t _pbCmdTickCount = 0;

    bool _translitTrackTitle = TRANSLIT_TRACK_TITLE_DEFAULT;
    static bool transliterateRussian(const char *src, char *dst);

public:
    EspodState state() const { return _state; }
    bool isDisabled() const { return _state == EspodState::Disabled; }

    /// @brief Deliberate disconnect (e.g. a physical "reset pairing"
    /// button) - unlike an unexpected BT dropout, this skips the Suspended
    /// grace period entirely and goes straight to Disabled.
    void forgetBtConnection();

    /// @brief Loads all persisted settings (currently just seek mode) -
    /// call once, explicitly, from setup()/app startup after storage::init()
    /// has run. Deliberately NOT done in the constructor: esPod is normally
    /// a global object, constructed before setup() runs and before NVS
    /// itself is ready - see storage.h.
    void loadSettingsFromStorage();

    /// @brief Applies an incoming Lingo SetShuffle command: updates
    /// shuffleStatus and runs the gesture detection that used to live in
    /// L0x04 (double-toggle shuffleSwitch() on pioarduino / N-toggle
    /// AP-mode-entry on bt-codecs, see esPod.cpp) - moved here so
    /// shuffleStatus and the gesture-tracking members can be private;
    /// nothing outside esPod needs them directly.
    void setShuffle(byte newStatus);

    /// @brief double-shuffle gesture
    void shuffleSwitch();

    /// @brief Sets and persists the seek mode - use this instead of writing
    /// _seekMode directly, so every place that changes it doesn't need to
    /// remember to save.
    void setSeekMode(SeekMode mode);

    /// @brief Advances to the next SeekMode (wrapping around), persisting
    /// the result via setSeekMode(). Currently wired to the hidden
    /// double-shuffle gesture in L0x04, but public and self-contained so a
    /// future settings UI (or anything else) can call it directly too.
    void cycleSeekMode();

private:
    // shuffleStatus and the gesture-tracking state below are only ever
    // touched through setShuffle() now - see its declaration above.
    byte shuffleStatus = 0x00;                    // 00 No Shuffle, 0x01 Tracks 0x02 Albums
    uint32_t _lastShuffleToggleTimestamp = INVALID_TIMESTAMP; // pioarduino double-toggle gesture (see esPod_conf.h)
#ifndef ARDUINO
    // bt-codecs mode-switch gesture state (see MODE_SWITCH_GESTURE_* in
    // esPod_conf.h) - independent of the pair above, it counts a run of
    // consecutive toggles rather than pairs.
    uint32_t _lastModeSwitchToggleTimestamp = INVALID_TIMESTAMP;
    uint8_t _modeSwitchToggleCount = 0;
#endif

    // FreeRTOS Queues
    QueueHandle_t _cmdQueue;
    QueueHandle_t _txQueue;
    QueueHandle_t _timerQueue;

    // FreeRTOS tasks (and methods...)
    TaskHandle_t _rxTaskHandle;
    TaskHandle_t _processTaskHandle;
    TaskHandle_t _txTaskHandle;
    TaskHandle_t _timerTaskHandle;

    static void _rxTask(void *pvParameters);
    static void _processTask(void *pvParameters);
    static void _txTask(void *pvParameters);
    static void _timerTask(void *pvParameters); // Add this line

    // FreeRTOS timers for delayed acks
    TimerHandle_t _pendingTimer_0x00;
    TimerHandle_t _pendingTimer_0x03;
    TimerHandle_t _pendingTimer_0x04;

    // Callbacks for each timer
    static void _pendingTimerCallback_0x00(TimerHandle_t xTimer);
    static void _pendingTimerCallback_0x03(TimerHandle_t xTimer);
    static void _pendingTimerCallback_0x04(TimerHandle_t xTimer);

    byte _pendingCmdId_0x00;
    byte _pendingCmdId_0x03;
    byte _pendingCmdId_0x04;

    // FreeRTOS timer and callback for status change notification
    TimerHandle_t _playPositionTimer;
    static void _playPositionTimerCallback(TimerHandle_t xTimer);

    // FreeRTOS timer and callback for PB_CMD
    TimerHandle_t _pbCmdTimer;
    static void _pbCmdTimerCallback(TimerHandle_t xTimer);
    byte _pbCmd;

#define NO_PENDING_STATUS_NOTIFICATION 0xFF
    byte _pendingStatusNotificationCmdId = NO_PENDING_STATUS_NOTIFICATION;

    TimerHandle_t _notificationTimer = nullptr;
    static void _notificationTimerTrampoline(TimerHandle_t xTimer);

    // Serial to the listening device
    IUart &_uart;

    // Packet utilities
    static byte _checksum(const byte *byteArray, uint32_t len);
    void _sendPacket(const byte *byteArray, uint32_t len);
    void _queuePacket(const byte *byteArray, uint32_t len);
    void _queuePacketToFront(const byte *byteArray, uint32_t len);
    void _processPacket(const byte *byteArray, uint32_t len);

    bool _rxIncomplete = false;

    EspodState _state = EspodState::Disabled;

    uint32_t _suspendTimeoutSec = SUSPEND_TIMEOUT_S_DEFAULT;

    uint8_t _lastPeerAddress[6] = {0};
    bool _hasLastPeerAddress = false;

    bool _explicitDisconnectPending = false;
    uint32_t _explicitDisconnectRequestedAt = 0;
    static constexpr uint32_t EXPLICIT_DISCONNECT_WINDOW_MS = 5000;

    TimerHandle_t _suspendTimer = nullptr;
    static void _suspendTimerCallback(TimerHandle_t xTimer);

    TimerHandle_t _reenableSettleTimer = nullptr;
    static void _reenableSettleTimerCallback(TimerHandle_t xTimer);

    void _handleBtConnected();
    void _handleBtDisconnected();
    void _enterSuspended();
    void _enterDisabled();
    void _enterEnabled();

    // Device metadata
    std::string _name = ESPIPOD_NAME;
    const uint8_t _SWMajor = 0x01;
    const uint8_t _SWMinor = 0x03;
    const uint8_t _SWrevision = 0x00;
    const char *_serialNumber = "AB345F7HIJK";

    // Outgoing playback commands go through this - set via attachPlaybackSource()
    IBluetoothPlaybackSource *_btSource = nullptr;

    // Applies pending metadata, handling the ack/notification dance.
    void _applyTrackMetadata(const TrackMetadata *pending, byte direction);
    
    // Fallback direction detection for peers that don't fill in
    // track_num/num_tracks meaningfully (observed: always 1/1 on at least
    // one Android AVRCP TG stack) - not guaranteed ordered by the AVRCP
    // spec, but observed to be a simple incrementing index there.
#define INVALID_TRACK_UID UINT64_MAX
    uint64_t trackUid = INVALID_TRACK_UID;
    uint64_t prevTrackUid = INVALID_TRACK_UID; 
    static uint64_t _uidToU64(const uint8_t uid[8]);

public:
    explicit esPod(IUart &uart);
    ~esPod();
    void resetState();

    // reset track's state
    void resetTrackState();

    /// @brief Attaches the Bluetooth backend that outgoing playback
    /// commands (play/pause/next/...) are sent to.
    void attachPlaybackSource(IBluetoothPlaybackSource &btSource);

    uint32_t getPlayPosition();

    // IBluetoothSourceEvents - called by the attached Bluetooth backend
    void onConnectionStateChanged(BtConnectionState state) override;
    void onPeerNameChanged(const char *peerName) override;
    void onPeerAddressChanged(const uint8_t bdAddr[6]) override;
    void onPlayStateChanged(BtPlayState state) override;
    void onTrackMetadata(const TrackMetadata &metadata, byte direction) override;
    void onPlayPosition(uint32_t positionMs) override;
    void onTrackChange(uint8_t *uid) override;

    void scheduleNotification(TimerCallbackMessage *msg, uint32_t delay);
    void firePbCmdTimer(uint8_t pbCmd);
 };