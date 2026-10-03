#include "esPod.h"

//-----------------------------------------------------------------------
//|                      Cardinal tasks and Timers                      |
//-----------------------------------------------------------------------
#pragma region Tasks
/// @brief RX Task, sifts through the incoming serial data and compiles packets that pass the checksum and passes them to the processing Queue _cmdQueue. Also handles timeouts and can trigger state resets.
/// @param pvParameters Unused
void esPod::_rxTask(void *pvParameters)
{
    esPod *esPodInstance = static_cast<esPod *>(pvParameters);

    byte prevByte = 0x00;
    byte incByte = 0x00;
    byte buf[MAX_PACKET_SIZE] = {0x00};
    uint32_t expLength = 0;
    uint32_t cursor = 0;

    unsigned long lastByteRX = platform::time_now_ms();   // Last time a byte was RXed in a packet
    unsigned long lastActivity = platform::time_now_ms(); // Last time any RX activity was detected

    aapCommand cmd;

#ifdef STACK_HIGH_WATERMARK_LOG
    UBaseType_t uxHighWaterMark;
    UBaseType_t minHightWaterMark = RX_TASK_STACK_SIZE;
#endif

    while (true)
    {
// Stack high watermark logging
#ifdef STACK_HIGH_WATERMARK_LOG
        uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
        if (uxHighWaterMark < minHightWaterMark)
        {
            minHightWaterMark = uxHighWaterMark;
            ESP_LOGI("HWM", "RX Task High Watermark: %d, used stack: %d", minHightWaterMark, RX_TASK_STACK_SIZE - minHightWaterMark);
        }
#endif

        // If the esPod is disabled, flush the RX buffer and wait for 2*RX_TASK_INTERVAL_MS before checking again
        if (esPodInstance->isDisabled())
        {
            while (esPodInstance->_uart.available())
            {
                esPodInstance->_uart.read();
            }
            vTaskDelay(pdMS_TO_TICKS(2 * RX_TASK_INTERVAL_MS));
            continue;
        }
        else // esPod is enabled, process away !
        {
            // Use of while instead of if()
            while (esPodInstance->_uart.available())
            {
                // Timestamping the last activity on RX
                lastActivity = platform::time_now_ms();
                incByte = esPodInstance->_uart.read();
                // If we are not in the middle of a RX, and we receive a 0xFF 0x55, start sequence, reset expected length and position cursor
                if (prevByte == 0xFF && incByte == 0x55 && !esPodInstance->_rxIncomplete)
                {
                    lastByteRX = platform::time_now_ms();
                    esPodInstance->_rxIncomplete = true;
                    expLength = 0;
                    cursor = 0;
                }
                else if (esPodInstance->_rxIncomplete)
                {
                    // Timestamping the last byte received
                    lastByteRX = platform::time_now_ms();
                    // Expected length has not been received yet
                    if (expLength == 0 && cursor == 0)
                    {
                        expLength = incByte; // First byte after 0xFF 0x55
                        if (expLength > MAX_PACKET_SIZE)
                        {
                            ESP_LOGW(__func__, "Expected length is too long, discarding packet");
                            esPodInstance->_rxIncomplete = false;
                            // TODO: Send a NACK to the Accessory
                        }
                        else if (expLength == 0)
                        {
                            ESP_LOGW(__func__, "Expected length is 0, discarding packet");
                            esPodInstance->_rxIncomplete = false;
                            // TODO: Send a NACK to the Accessory
                        }
                    }
                    else // Length is already received
                    {
                        buf[cursor++] = incByte;
                        if (cursor == expLength + 1)
                        {
                            // We have received the expected length + checksum
                            esPodInstance->_rxIncomplete = false;
                            // Check the checksum
                            byte calcChecksum = esPod::_checksum(buf, expLength);
                            if (calcChecksum == incByte)
                            {
                                // Checksum is correct, send the packet to the processing queue
                                // Allocate memory for the payload so it doesn't become out of scope
                                cmd.payload = new byte[expLength];
                                cmd.length = expLength;
                                memcpy(cmd.payload, buf, expLength);
                                if (xQueueSend(esPodInstance->_cmdQueue, &cmd, pdMS_TO_TICKS(5)) == pdTRUE)
                                {
                                    ESP_LOGD(__func__, "Packet received and sent to processing queue");
                                }
                                else
                                {
                                    ESP_LOGW(__func__, "Packet received but could not be sent to processing queue. Discarding");
                                    delete[] cmd.payload;
                                    cmd.payload = nullptr;
                                    cmd.length = 0;
                                }
                            }
                            else // Checksum mismatch
                            {
                                ESP_LOGW(__func__, "Checksum mismatch, discarding packet");
                                // TODO: Send a NACK to the Accessory
                            }
                        }
                    }
                }
                else // We are not in the middle of a packet, but we received a byte
                {
                    ESP_LOGD(__func__, "Received byte 0x%02X outside of a packet, discarding", incByte);
                }
                // Always update the previous byte
                prevByte = incByte;
            }
            if (esPodInstance->_rxIncomplete && platform::time_now_ms() - lastByteRX > INTERBYTE_TIMEOUT) // If we are in the middle of a packet and we haven't received a byte in 1s, discard the packet
            {
                ESP_LOGW(__func__, "Packet incomplete, discarding");
                esPodInstance->_rxIncomplete = false;
                // cmd.payload = nullptr;
                // cmd.length = 0;
                // TODO: Send a NACK to the Accessory
            }
            if (platform::time_now_ms() - lastActivity > SERIAL_TIMEOUT) // If we haven't received any byte in 30s, reset the RX state
            {
                // Reset the timestamp for next Serial timeout
                lastActivity = platform::time_now_ms();
#ifndef NO_RESET_ON_SERIAL_TIMEOUT
                ESP_LOGW(__func__, "No activity in %lu ms, resetting RX state", SERIAL_TIMEOUT);
                esPodInstance->resetState();
#endif
            }
            vTaskDelay(pdMS_TO_TICKS(RX_TASK_INTERVAL_MS));
        }
    }
}

/// @brief Processor task retrieving from the cmdQueue and processing the commands
/// @param pvParameters
void esPod::_processTask(void *pvParameters)
{
    esPod *esPodInstance = static_cast<esPod *>(pvParameters);
    aapCommand incCmd;

#ifdef STACK_HIGH_WATERMARK_LOG
    UBaseType_t uxHighWaterMark;
    UBaseType_t minHightWaterMark = PROCESS_TASK_STACK_SIZE;
#endif

    while (true)
    {
// Stack high watermark logging
#ifdef STACK_HIGH_WATERMARK_LOG
        uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
        if (uxHighWaterMark < minHightWaterMark)
        {
            minHightWaterMark = uxHighWaterMark;
            ESP_LOGI("HWM", "Process Task High Watermark: %d, used stack: %d", minHightWaterMark, PROCESS_TASK_STACK_SIZE - minHightWaterMark);
        }
#endif

        // If the esPod is disabled, check the queue and purge it before jumping to the next cycle
        if (esPodInstance->isDisabled())
        {
            while (xQueueReceive(esPodInstance->_cmdQueue, &incCmd, 0) == pdTRUE) // Non blocking receive
            {
                // Do not process, just free the memory
                delete[] incCmd.payload;
                incCmd.payload = nullptr;
                incCmd.length = 0;
            }
            vTaskDelay(pdMS_TO_TICKS(2 * PROCESS_INTERVAL_MS));
            continue;
        }
        if (xQueueReceive(esPodInstance->_cmdQueue, &incCmd, 0) == pdTRUE) // Non blocking receive
        {
            // Process the command
            esPodInstance->_processPacket(incCmd.payload, incCmd.length);
            // Free the memory allocated for the payload
            delete[] incCmd.payload;
            incCmd.payload = nullptr;
            incCmd.length = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(PROCESS_INTERVAL_MS));
    }
}

/// @brief Transmit task, retrieves from the txQueue and sends the packets over Serial at high priority but wider timing
/// @param pvParameters
void esPod::_txTask(void *pvParameters)
{
    esPod *esPodInstance = static_cast<esPod *>(pvParameters);
    aapCommand txCmd;

#ifdef STACK_HIGH_WATERMARK_LOG
    UBaseType_t uxHighWaterMark;
    UBaseType_t minHightWaterMark = TX_TASK_STACK_SIZE;
#endif

    while (true)
    {
// Stack high watermark logging
#ifdef STACK_HIGH_WATERMARK_LOG
        uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
        if (uxHighWaterMark < minHightWaterMark)
        {
            minHightWaterMark = uxHighWaterMark;
            ESP_LOGI("HWM", "TX Task High Watermark: %d, used stack: %d", minHightWaterMark, TX_TASK_STACK_SIZE - minHightWaterMark);
        }
#endif

        // If the esPod is disabled, check the queue and purge it before jumping to the next cycle
        if (esPodInstance->isDisabled())
        {
            while (xQueueReceive(esPodInstance->_txQueue, &txCmd, 0) == pdTRUE)
            {
                // Do not process, just free the memory
                delete[] txCmd.payload;
                txCmd.payload = nullptr;
                txCmd.length = 0;
            }
            vTaskDelay(pdMS_TO_TICKS(TX_INTERVAL_MS));
            continue;
        }
        if (!esPodInstance->_rxIncomplete && esPodInstance->_pendingCmdId_0x00 == 0x00 && esPodInstance->_pendingCmdId_0x03 == 0x00 && esPodInstance->_pendingCmdId_0x04 == 0x00) //_rxTask is not in the middle of a packet, there isn't a valid pending for either lingoes
        {
            // Retrieve from the queue and send the packet
            if (xQueueReceive(esPodInstance->_txQueue, &txCmd, 0) == pdTRUE)
            {
                // vTaskDelay(pdMS_TO_TICKS(TX_INTERVAL_MS));
                // Send the packet
                esPodInstance->_sendPacket(txCmd.payload, txCmd.length);
                // Free the memory allocated for the payload
                delete[] txCmd.payload;
                txCmd.payload = nullptr;
                txCmd.length = 0;
            }
            vTaskDelay(pdMS_TO_TICKS(TX_INTERVAL_MS));
        }
        else
        {
            vTaskDelay(pdMS_TO_TICKS(RX_TASK_INTERVAL_MS));
        }
    }
}

/// @brief Low priority task to queue acks *outside* of the timer interrupt context
/// @param pvParameters
void esPod::_timerTask(void *pvParameters)
{
    esPod *esPodInstance = static_cast<esPod *>(pvParameters);
    TimerCallbackMessage msg;

    while (true)
    {
        if (xQueueReceive(esPodInstance->_timerQueue, &msg, 0) == pdTRUE)
        {
            if (msg.targetLingo == 0x00)
            {
                // esPodInstance->L0x00_0x02_iPodAck(iPodAck_OK, msg.cmdID);
                L0x00::_0x02_iPodAck(esPodInstance, iPodAck_OK, msg.cmdID);
            }
            else if (msg.targetLingo == 0x04)
            {
                // esPodInstance->L0x04_0x01_iPodAck(iPodAck_OK, msg.cmdID);
                L0x04::_0x01_iPodAck(esPodInstance, iPodAck_OK, msg.cmdID);
                if (msg.cmdID == esPodInstance->trackChangeAckPending)
                {
                    esPodInstance->trackChangeAckPending = 0x00;
                }
#if TOTAL_NUM_TRACKS == 3
                L0x04::_0x27_PlayStatusNotification(esPodInstance, 0x01, START_INDEX);
                if (msg.cmdID == L0x04_SetCurrentPlayingTrack)
                    esPodInstance->pendingSetCurrentPlayingTrackTimestamp = platform::time_now_ms();
#endif
            }
            else if (msg.targetLingo == 0x03)
            {
                // esPodInstance->L0x04_0x01_iPodAck(iPodAck_OK, msg.cmdID);
                L0x03::_0x00_iPodAck(esPodInstance, iPodAck_OK, msg.cmdID);
                if (msg.cmdID == esPodInstance->trackChangeAckPending)
                {
                    esPodInstance->trackChangeAckPending = 0x00;
                }
            }
            else if (msg.targetLingo == 0x27)
            {
                if (esPodInstance->playStatusNotificationState == NOTIF_ON) {
                    if (msg.cmdID == 0x04) {
                        // Playback track position changed
                        if (esPodInstance->playStatus == PB_STATE_PLAYING
                            && esPodInstance->playStatusNotificationState == NOTIF_ON
                            && esPodInstance->trackChangeAckPending == 0x00) {
                            uint32_t playPosition = esPodInstance->getPlayPosition();
                            if (playPosition != esPodInstance->lastPlayPosition) {
                                esPodInstance->lastPlayPosition = playPosition; 
                                L0x04::_0x27_PlayStatusNotification(esPodInstance, msg.cmdID, playPosition);
                            }
                        }
                    } else if (msg.cmdID == 0x01) {
                        // Playback track changed
                        esPodInstance->currentTrackIndex = esPodInstance->pendingTrackIndex;
                        L0x04::_0x27_PlayStatusNotification(esPodInstance, msg.cmdID,
                            esPodInstance->currentTrackIndex != INVALID_TRACK_NUM ? esPodInstance->currentTrackIndex : START_INDEX);
                    } else if (msg.cmdID == 0x00) {
                        // Playback stopped 
                        L0x04::_0x27_PlayStatusNotification(esPodInstance, msg.cmdID);
                    }
                }
                if (esPodInstance->_pendingStatusNotificationCmdId == msg.cmdID) {
                    esPodInstance->_pendingStatusNotificationCmdId = NO_PENDING_STATUS_NOTIFICATION;
                }
            }
            else if (msg.targetLingo == 0x29)
            {
                switch (esPodInstance->_seekMode)
                {
                case SeekMode::FastForwardRewindPressHoldRelease:
                    if (++esPodInstance->_pbCmdTickCount >= MAX_SEEK_HOLD_TICKS) {
                        ESP_LOGW(IPOD_TAG, "Seek watchdog fired, forcing RELEASED for 0x%02x", esPodInstance->_pbCmd);
                        if (esPodInstance->_btSource) {
                            if (esPodInstance->_pbCmd == PB_CMD_SEEK_FF) esPodInstance->_btSource->endFastForward();
                            else if (esPodInstance->_pbCmd == PB_CMD_SEEK_RW) esPodInstance->_btSource->endRewind();
                        }
                        esPodInstance->_pbCmd = 0x00;
                        xTimerStop(esPodInstance->_pbCmdTimer, 0);
                    }
                    break;
                case SeekMode::VolumeClick:
                case SeekMode::FastForwardRewindClick:
                    if (msg.cmdID == PB_CMD_SEEK_FF)
                    {
                        if (esPodInstance->_btSource) {
                            if (esPodInstance->_seekMode == SeekMode::VolumeClick) {
                                ESP_LOGI(IPOD_TAG, "IBluetoothSource::volume_up()");
                                esPodInstance->_btSource->volume_up();
                            } else if (esPodInstance->_seekMode == SeekMode::FastForwardRewindClick) {
                                if (esPodInstance->playStatus == PB_STATE_PLAYING) {
                                    ESP_LOGI(IPOD_TAG, "IBluetoothSource::fast_forward()");
                                    esPodInstance->_btSource->fast_forward();
                                }
                            }
                        }
                    }
                    else if (msg.cmdID == PB_CMD_SEEK_RW)
                    {
                        if (esPodInstance->_btSource) {
                            if (esPodInstance->_seekMode == SeekMode::VolumeClick) {
                                ESP_LOGI(IPOD_TAG, "IBluetoothSource::volume_down()");
                                esPodInstance->_btSource->volume_down();
                            } else if (esPodInstance->_seekMode == SeekMode::FastForwardRewindClick) {
                                if (esPodInstance->playStatus == PB_STATE_PLAYING) {
                                    ESP_LOGI(IPOD_TAG, "IBluetoothSource::rewind()");
                                    esPodInstance->_btSource->rewind();
                                }
                            }
                        }
                    }
                    break;
                
                case SeekMode::MaxMode:
                    break;
                }
            }
            else if (msg.targetLingo == INTERNAL_LINGO)
            {
                if (msg.cmdID == INTERNAL_EVT_SUSPEND_TIMEOUT)
                    esPodInstance->_enterDisabled();
                else if (msg.cmdID == INTERNAL_EVT_REENABLE_SETTLE)
                    esPodInstance->_enterEnabled();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TIMER_INTERVAL_MS));
    }
}

void esPod::_notificationTimerTrampoline(TimerHandle_t xTimer) {
    auto *self = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    if (self == nullptr) return;

    TimerCallbackMessage msg;
    msg.targetLingo = 0x27;
    msg.cmdID = self->_pendingStatusNotificationCmdId;
    
    ESP_LOGD(IPOD_TAG, "Scheduled status notification 0x%02x", msg.cmdID);

    if (xQueueSend(self->_timerQueue, &msg, 0) != pdPASS) {
        ESP_LOGE(IPOD_TAG, "Failed to send msg to timerQueue");
        self->_pendingStatusNotificationCmdId = NO_PENDING_STATUS_NOTIFICATION;
    }
}
#pragma endregion

#pragma region Timer Callbacks

/// @brief Callback for L0x00 pending Ack timer
/// @param xTimer
void esPod::_pendingTimerCallback_0x00(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = {esPodInstance->_pendingCmdId_0x00, 0x00};
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}

/// @brief Callback for L0x03 pending Ack timer
/// @param xTimer
void esPod::_pendingTimerCallback_0x03(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = {esPodInstance->_pendingCmdId_0x03, 0x03};
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}

/// @brief Callback for L0x04 pending Ack timer
/// @param xTimer
void esPod::_pendingTimerCallback_0x04(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = {esPodInstance->_pendingCmdId_0x04, 0x04};
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}

/// @brief Callback for play position notification timer
/// @param xTimer
void esPod::_playPositionTimerCallback(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = { .cmdID = 0x04, .targetLingo = 0x27};
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}

/// @brief Callback for PB_CMD timer
/// @param xTimer
void esPod::_pbCmdTimerCallback(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = { .cmdID = esPodInstance->_pbCmd, .targetLingo = 0x29};
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}

/// @brief Callback for the Suspended->Disabled grace-period timer
/// @param xTimer
void esPod::_suspendTimerCallback(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = { .cmdID = INTERNAL_EVT_SUSPEND_TIMEOUT, .targetLingo = INTERNAL_LINGO };
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}

/// @brief Callback for the Disabled->Enabled settle-pause timer (used when
/// a different peer reconnects while Suspended)
/// @param xTimer
void esPod::_reenableSettleTimerCallback(TimerHandle_t xTimer)
{
    esPod *esPodInstance = static_cast<esPod *>(pvTimerGetTimerID(xTimer));
    TimerCallbackMessage msg = { .cmdID = INTERNAL_EVT_REENABLE_SETTLE, .targetLingo = INTERNAL_LINGO };
    xQueueSendFromISR(esPodInstance->_timerQueue, &msg, NULL);
}
#pragma endregion

//-----------------------------------------------------------------------
//|                          Packet management                          |
//-----------------------------------------------------------------------
#pragma region Packet management
/// @brief //Calculates the checksum of a packet that starts from i=0 ->Lingo to i=len -> Checksum
/// @param byteArray Array from Lingo byte to Checksum byte
/// @param len Length of array (Lingo byte to Checksum byte)
/// @return Calculated checksum for comparison
byte esPod::_checksum(const byte *byteArray, uint32_t len)
{
    uint32_t tempChecksum = len;
    for (int i = 0; i < len; i++)
    {
        tempChecksum += byteArray[i];
    }
    tempChecksum = 0x100 - (tempChecksum & 0xFF);
    return (byte)tempChecksum;
}

/// @brief Composes and sends a packet over the _targetSerial
/// @param byteArray Array to send, starting with the Lingo byte and without the checksum byte
/// @param len Length of the array to send
void esPod::_sendPacket(const byte *byteArray, uint32_t len)
{
    uint32_t finalLength = len + 4;
    byte tempBuf[finalLength] = {0x00};

    tempBuf[0] = 0xFF;
    tempBuf[1] = 0x55;
    tempBuf[2] = (byte)len;
    for (uint32_t i = 0; i < len; i++)
    {
        tempBuf[3 + i] = byteArray[i];
    }
    tempBuf[3 + len] = esPod::_checksum(byteArray, len);

    _uart.write(tempBuf, finalLength);
}

/// @brief Adds a packet to the transmit queue
/// @param byteArray Array of bytes to add to the queue
/// @param len Length of data in the array
void esPod::_queuePacket(const byte *byteArray, uint32_t len)
{
    aapCommand cmdToQueue;
    cmdToQueue.payload = new byte[len];
    cmdToQueue.length = len;
    memcpy(cmdToQueue.payload, byteArray, len);
    if (xQueueSend(_txQueue, &cmdToQueue, pdMS_TO_TICKS(5)) != pdTRUE)
    {
        ESP_LOGW(__func__, "Could not queue packet");
        delete[] cmdToQueue.payload;
        cmdToQueue.payload = nullptr;
        cmdToQueue.length = 0;
    }
}

/// @brief Adds a packet to the transmit queue, but at the front for immediate processing
/// @param byteArray Array of bytes to add to the queue
/// @param len Length of data in the array
void esPod::_queuePacketToFront(const byte *byteArray, uint32_t len)
{
    aapCommand cmdToQueue;
    cmdToQueue.payload = new byte[len];
    cmdToQueue.length = len;
    memcpy(cmdToQueue.payload, byteArray, len);
    if (xQueueSendToFront(_txQueue, &cmdToQueue, pdMS_TO_TICKS(5)) != pdTRUE)
    {
        ESP_LOGW(__func__, "Could not queue packet");
        delete[] cmdToQueue.payload;
        cmdToQueue.payload = nullptr;
        cmdToQueue.length = 0;
    }
}

/// @brief Processes a valid packet and calls the relevant Lingo processor
/// @param byteArray Checksum-validated packet starting at LingoID
/// @param len Length of valid data in the packet
void esPod::_processPacket(const byte *byteArray, uint32_t len)
{
    byte rxLingoID = byteArray[0];
    const byte *subPayload = byteArray + 1; // Squeeze the Lingo out
    uint32_t subPayloadLen = len - 1;
    switch (rxLingoID) // 0x00 is general Lingo and 0x04 is extended Lingo. Nothing else is expected from the Mini
    {
    case 0x00: // General Lingo
        ESP_LOGD(IPOD_TAG, "Lingo 0x00 Packet in processor,payload length: %d", subPayloadLen);
        L0x00::processLingo(this, subPayload, subPayloadLen);
        break;

    case 0x03: // Display Remote Lingo
        ESP_LOGD(IPOD_TAG, "Lingo 0x03 Packet in processor,payload length: %d", subPayloadLen);
        L0x03::processLingo(this, subPayload, subPayloadLen);
        break;

    case 0x04: // Extended Interface Lingo
        ESP_LOGD(IPOD_TAG, "Lingo 0x04 Packet in processor,payload length: %d", subPayloadLen);
        L0x04::processLingo(this, subPayload, subPayloadLen);
        break;

    default:
        ESP_LOGW(IPOD_TAG, "Unknown Lingo packet : L0x%02x 0x%02x", rxLingoID, byteArray[1]);
        break;
    }
}
#pragma endregion

//-----------------------------------------------------------------------
//|         Constructor, reset, attachCallback for PB control           |
//-----------------------------------------------------------------------
#pragma region Constructor, destructor, reset and external PB Contoller attach
/// @brief Constructor for the esPod class
/// @param targetSerial (Serial) stream on which the esPod will be communicating
esPod::esPod(IUart &uart)
    : _uart(uart)
{
    // Create queues with pointer structures to byte arrays
    _cmdQueue = xQueueCreate(CMD_QUEUE_SIZE, sizeof(aapCommand));
    _txQueue = xQueueCreate(TX_QUEUE_SIZE, sizeof(aapCommand));
    _timerQueue = xQueueCreate(TIMER_QUEUE_SIZE, sizeof(TimerCallbackMessage));
    if (_cmdQueue == NULL || _txQueue == NULL || _timerQueue == NULL) // Add _timerQueue check
    {
        ESP_LOGE(IPOD_TAG, "Could not create queues");
    }

    // Create FreeRTOS tasks for compiling incoming commands, processing commands and transmitting commands
    if (_cmdQueue != NULL && _txQueue != NULL && _timerQueue != NULL) // Add _timerQueue check
    {
        xTaskCreatePinnedToCore(_rxTask, "RX Task", RX_TASK_STACK_SIZE, this, RX_TASK_PRIORITY, &_rxTaskHandle, 1);
        xTaskCreatePinnedToCore(_processTask, "Processor Task", PROCESS_TASK_STACK_SIZE, this, PROCESS_TASK_PRIORITY, &_processTaskHandle, 1);
        xTaskCreatePinnedToCore(_txTask, "Transmit Task", TX_TASK_STACK_SIZE, this, TX_TASK_PRIORITY, &_txTaskHandle, 1);
        xTaskCreatePinnedToCore(_timerTask, "Timer Task", TIMER_TASK_STACK_SIZE, this, TIMER_TASK_PRIORITY, &_timerTaskHandle, 1);
        if (_rxTaskHandle == NULL || _processTaskHandle == NULL || _txTaskHandle == NULL || _timerTaskHandle == NULL)
        {
            ESP_LOGE(IPOD_TAG, "Could not create tasks");
        }
        else
        {
            _pendingTimer_0x00 = xTimerCreate("Pending Timer 0x00", pdMS_TO_TICKS(1000), pdFALSE, this, esPod::_pendingTimerCallback_0x00);
            _pendingTimer_0x03 = xTimerCreate("Pending Timer 0x03", pdMS_TO_TICKS(1000), pdFALSE, this, esPod::_pendingTimerCallback_0x03);
            _pendingTimer_0x04 = xTimerCreate("Pending Timer 0x04", pdMS_TO_TICKS(1000), pdFALSE, this, esPod::_pendingTimerCallback_0x04);
            _playPositionTimer = xTimerCreate("Play position Timer", pdMS_TO_TICKS(500), pdTRUE, this, esPod::_playPositionTimerCallback);
            _notificationTimer = xTimerCreate("Delayed status notification Timer", 1, pdFALSE, (void *)this, esPod::_notificationTimerTrampoline);
            _pbCmdTimer = xTimerCreate("PB_CMD Timer", pdMS_TO_TICKS(250), pdTRUE, (void *)this, esPod::_pbCmdTimerCallback);
            _suspendTimer = xTimerCreate("Suspend Timer", pdMS_TO_TICKS(SUSPEND_TIMEOUT_S_DEFAULT * 1000UL), pdFALSE, this, esPod::_suspendTimerCallback);
            _reenableSettleTimer = xTimerCreate("Reenable Settle Timer", pdMS_TO_TICKS(REENABLE_SETTLE_MS_DEFAULT), pdFALSE, this, esPod::_reenableSettleTimerCallback);

            if (_pendingTimer_0x00 == NULL || _pendingTimer_0x03 == NULL || _pendingTimer_0x04 == NULL
                || _playPositionTimer == NULL || _notificationTimer == NULL || _pbCmdTimer == NULL
                || _suspendTimer == NULL || _reenableSettleTimer == NULL) 
            {
                ESP_LOGE(IPOD_TAG, "Could not create timers");
            }
        }
    }
    else
    {
        ESP_LOGE(IPOD_TAG, "Could not create tasks, queues not created");
    }
}

/// @brief Destructor for the esPod class. Normally not used.
esPod::~esPod()
{
    aapCommand tempCmd;
    vTaskDelete(_rxTaskHandle);
    vTaskDelete(_processTaskHandle);
    vTaskDelete(_txTaskHandle);
    vTaskDelete(_timerTaskHandle);

    // Stop timers that might be running
    stopTimer(_pendingTimer_0x00);
    stopTimer(_pendingTimer_0x03);
    stopTimer(_pendingTimer_0x04);
    stopTimer(_playPositionTimer);
    stopTimer(_notificationTimer);
    stopTimer(_pbCmdTimer);
    stopTimer(_suspendTimer);
    stopTimer(_reenableSettleTimer);
        
    xTimerDelete(_pendingTimer_0x00, 0);
    xTimerDelete(_pendingTimer_0x03, 0);
    xTimerDelete(_pendingTimer_0x04, 0);
    xTimerDelete(_playPositionTimer, 0);
    xTimerDelete(_notificationTimer, 0);
    xTimerDelete(_pbCmdTimer, 0);
    xTimerDelete(_suspendTimer, 0);
    xTimerDelete(_reenableSettleTimer, 0);

    // Remember to deallocate memory
    while (xQueueReceive(_cmdQueue, &tempCmd, 0) == pdTRUE)
    {
        delete[] tempCmd.payload;
        tempCmd.payload = nullptr;
        tempCmd.length = 0;
    }

    while (xQueueReceive(_txQueue, &tempCmd, 0) == pdTRUE)
    {
        delete[] tempCmd.payload;
        tempCmd.payload = nullptr;
        tempCmd.length = 0;
    }

    vQueueDelete(_cmdQueue);
    vQueueDelete(_txQueue);
    vQueueDelete(_timerQueue);
}

void esPod::resetState()
{

    ESP_LOGW(IPOD_TAG, "esPod resetState called");

    // State variables
    extendedInterfaceModeActive = false;

    // Metadata variables
    trackDuration = 1;
    playPosition = 0;

    // Playback Engine
    playStatus = PB_STATE_PAUSED;
    playStatusNotificationState = NOTIF_OFF;
    trackChangeAckPending = 0x00;
    shuffleStatus = 0x00;
    repeatStatus = 0x02;

    resetTrackState();

    trackUid = prevTrackUid = INVALID_TRACK_UID;

    // Reset the queues
    aapCommand tempCmd;

    // Remember to deallocate memory
    while (xQueueReceive(_cmdQueue, &tempCmd, 0) == pdTRUE)
    {
        delete[] tempCmd.payload;
        tempCmd.payload = nullptr;
        tempCmd.length = 0;
    }
    while (xQueueReceive(_txQueue, &tempCmd, 0) == pdTRUE)
    {
        delete[] tempCmd.payload;
        tempCmd.payload = nullptr;
        tempCmd.length = 0;
    }
    xQueueReset(_cmdQueue);
    xQueueReset(_txQueue);

    // Stop timers
    stopTimer(_pendingTimer_0x00);
    stopTimer(_pendingTimer_0x03);
    stopTimer(_pendingTimer_0x04);
    stopTimer(_playPositionTimer);
    stopTimer(_notificationTimer);
    stopTimer(_pbCmdTimer);
    stopTimer(_suspendTimer);
    stopTimer(_reenableSettleTimer);

    _pendingCmdId_0x00 = 0x00;
    _pendingCmdId_0x03 = 0x00;
    _pendingCmdId_0x04 = 0x00;
    _pendingStatusNotificationCmdId = NO_PENDING_STATUS_NOTIFICATION;
    _pbCmd = 0x00;
}

void esPod::resetTrackState()
{
    // TrackList variables
    currentTrackIndex = INVALID_TRACK_NUM;
    pendingTrackIndex = INVALID_TRACK_NUM;
#if TOTAL_NUM_TRACKS != 3
    for (uint16_t i = 0; i < TOTAL_NUM_TRACKS; i++)
        trackList[i] = 0;
    trackListPosition = INVALID_TRACK_NUM;
#else
    trackChangeCompletedTimestamp = INVALID_TIMESTAMP;
    pendingSetCurrentPlayingTrackTimestamp = INVALID_TIMESTAMP;
#endif
}

void esPod::attachPlaybackSource(IBluetoothPlaybackSource &btSource)
{
    _btSource = &btSource;
    _btSource->setEventSink(*this);
    ESP_LOGD(IPOD_TAG, "Bluetooth playback source attached.");
}

uint32_t esPod::getPlayPosition() {
    return playPosition;
}

//-----------------------------------------------------------------------
//|                    IBluetoothSourceEvents impl                      |
//-----------------------------------------------------------------------
void esPod::onConnectionStateChanged(BtConnectionState state)
{
    switch (state)
    {
    case BtConnectionState::Connecting:
        break; // identity not known yet - wait for Connected + onPeerAddressChanged
    case BtConnectionState::Connected:
        _handleBtConnected();
        break;
    case BtConnectionState::Disconnected:
        _handleBtDisconnected();
        break;
    }
}

void esPod::onPeerNameChanged(const char *peerName)
{
    _peer_name = peerName;
    ESP_LOGI(IPOD_TAG, "Peer connected: %s", peerName);
}

void esPod::onPeerAddressChanged(const uint8_t bdAddr[6])
{
    bool sameDevice = _hasLastPeerAddress && memcmp(_lastPeerAddress, bdAddr, 6) == 0;
    memcpy(_lastPeerAddress, bdAddr, 6);
    _hasLastPeerAddress = true;

    if (_state != EspodState::Suspended)
        return; // fresh connect from Disabled - handled in _handleBtConnected

    stopTimer(_suspendTimer);

    if (sameDevice)
    {
        ESP_LOGI(IPOD_TAG, "Reconnected same peer while suspended - resuming session");
        _enterEnabled();
    }
    else
    {
        ESP_LOGI(IPOD_TAG, "Reconnected different peer while suspended - forcing clean state");
        _enterDisabled();
        startTimer(_reenableSettleTimer, REENABLE_SETTLE_MS_DEFAULT);
    }
}

void esPod::_handleBtConnected()
{
    if (_state == EspodState::Disabled)
    {
        ESP_LOGI(IPOD_TAG, "Bluetooth connected, espod enabled");
        _enterEnabled();
    }
    // if _state == Suspended, onPeerAddressChanged (fired right after this)
    // makes the actual same/different-peer decision
}

void esPod::_handleBtDisconnected()
{
    if (_explicitDisconnectPending)
    {
        _explicitDisconnectPending = false;
        bool withinWindow = (platform::time_now_ms() - _explicitDisconnectRequestedAt) < EXPLICIT_DISCONNECT_WINDOW_MS;
        if (withinWindow)
        {
            ESP_LOGI(IPOD_TAG, "Explicit disconnect, espod disabled (no suspend grace period)");
            stopTimer(_suspendTimer);
            _enterDisabled();
            return;
        }
        // stale flag (forgetConnection() was likely called with no active
        // session to actually tear down) - fall through to normal handling
    }

    if (_state == EspodState::Suspended)
        return; // failed reconnect attempt - keep the original grace window running

    if (_state == EspodState::Enabled)
    {
        ESP_LOGI(IPOD_TAG, "Bluetooth disconnected, espod suspended for up to %lus", (unsigned long)_suspendTimeoutSec);
        _enterSuspended();
    }
}

void esPod::_enterSuspended()
{
    _state = EspodState::Suspended;
    playStatus = PB_STATE_PAUSED; // no real audio source while suspended
    stopTimer(_pbCmdTimer);       // nothing to send FF/REW clicks to
    startTimer(_suspendTimer, _suspendTimeoutSec * 1000UL);
}

void esPod::_enterDisabled()
{
    stopTimer(_suspendTimer);
    _state = EspodState::Disabled;
    resetState();
}

void esPod::_enterEnabled()
{
    stopTimer(_suspendTimer);
    stopTimer(_reenableSettleTimer);
    _state = EspodState::Enabled;
}

void esPod::forgetBtConnection()
{
    if (_btSource == nullptr) return;
    _explicitDisconnectPending = true;
    _explicitDisconnectRequestedAt = platform::time_now_ms();
    _btSource->forgetConnection();
}

void esPod::onPlayStateChanged(BtPlayState state)
{
    playStatus = (state == BtPlayState::Playing && _state == EspodState::Enabled) ? PB_STATE_PLAYING : PB_STATE_PAUSED;
    ESP_LOGI(IPOD_TAG, "Bluetooth play state changed, playStatus = %d", playStatus);
}

void esPod::onPlayPosition(uint32_t positionMs)
{
    playPosition = positionMs;
}

void esPod::onTrackChange(uint8_t *uid)
{
    ESP_LOGI(IPOD_TAG,
            "Track UID: %02X%02X%02X%02X%02X%02X%02X%02X",
            uid[0], uid[1], uid[2], uid[3],
            uid[4], uid[5], uid[6], uid[7]);

    trackUid = _uidToU64((const uint8_t *)uid);
    if (prevTrackUid == INVALID_TRACK_UID) prevTrackUid = trackUid;
}

void esPod::onTrackMetadata(const TrackMetadata &metadata, byte direction)
{
    if (direction == BROWSE_DIRECTION_NONE && trackUid != INVALID_TRACK_UID)
    {
        // track_num/num_tracks didn't distinguish prev/next (e.g.
        // both reported as 1) - fall back to the track UID.
        direction = (trackUid < prevTrackUid) ? BROWSE_DIRECTION_PREV : BROWSE_DIRECTION_NEXT;
        ESP_LOGD("BT_SRC", "UID fallback -> %s",
                    direction == BROWSE_DIRECTION_PREV ? "PREV" : "NEXT");
    }

    _applyTrackMetadata(&metadata, direction);

    prevTrackUid = trackUid;
}

uint64_t esPod::_uidToU64(const uint8_t uid[8])
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
    {
        v = (v << 8) | uid[i];
    }
    return v;
}

/// @brief Transliterates Russian Cyrillic characters from UTF-8 to Latin characters.
/// @param src Source UTF-8 string.
/// @param dst Destination buffer.
/// @return true if at least one Russian character was transliterated, false otherwise.
bool esPod::transliterateRussian(const char *src, char *dst)
{
    static const struct
    {
        unsigned char c1;
        unsigned char c2;
        const char *text;
    } map[] =
    {
        { 0xD0, 0x90, "A" },    // А
        { 0xD0, 0x91, "B" },    // Б
        { 0xD0, 0x92, "V" },    // В
        { 0xD0, 0x93, "G" },    // Г
        { 0xD0, 0x94, "D" },    // Д
        { 0xD0, 0x95, "E" },    // Е
        { 0xD0, 0x96, "Zh" },   // Ж
        { 0xD0, 0x97, "Z" },    // З
        { 0xD0, 0x98, "I" },    // И
        { 0xD0, 0x99, "Y" },    // Й
        { 0xD0, 0x9A, "K" },    // К
        { 0xD0, 0x9B, "L" },    // Л
        { 0xD0, 0x9C, "M" },    // М
        { 0xD0, 0x9D, "N" },    // Н
        { 0xD0, 0x9E, "O" },    // О
        { 0xD0, 0x9F, "P" },    // П
        { 0xD0, 0xA0, "R" },    // Р
        { 0xD0, 0xA1, "S" },    // С
        { 0xD0, 0xA2, "T" },    // Т
        { 0xD0, 0xA3, "U" },    // У
        { 0xD0, 0xA4, "F" },    // Ф
        { 0xD0, 0xA5, "Kh" },   // Х
        { 0xD0, 0xA6, "Ts" },   // Ц
        { 0xD0, 0xA7, "Ch" },   // Ч
        { 0xD0, 0xA8, "Sh" },   // Ш
        { 0xD0, 0xA9, "Shch" }, // Щ
        { 0xD0, 0xAA, "" },     // Ъ
        { 0xD0, 0xAB, "Y" },    // Ы
        { 0xD0, 0xAC, "" },     // Ь
        { 0xD0, 0xAD, "E" },    // Э
        { 0xD0, 0xAE, "Yu" },   // Ю
        { 0xD0, 0xAF, "Ya" },   // Я

        { 0xD0, 0xB0, "a" },    // а
        { 0xD0, 0xB1, "b" },    // б
        { 0xD0, 0xB2, "v" },    // в
        { 0xD0, 0xB3, "g" },    // г
        { 0xD0, 0xB4, "d" },    // д
        { 0xD0, 0xB5, "e" },    // е
        { 0xD0, 0xB6, "zh" },   // ж
        { 0xD0, 0xB7, "z" },    // з
        { 0xD0, 0xB8, "i" },    // и
        { 0xD0, 0xB9, "y" },    // й
        { 0xD0, 0xBA, "k" },    // к
        { 0xD0, 0xBB, "l" },    // л
        { 0xD0, 0xBC, "m" },    // м
        { 0xD0, 0xBD, "n" },    // н
        { 0xD0, 0xBE, "o" },    // о
        { 0xD0, 0xBF, "p" },    // п

        { 0xD1, 0x80, "r" },    // р
        { 0xD1, 0x81, "s" },    // с
        { 0xD1, 0x82, "t" },    // т
        { 0xD1, 0x83, "u" },    // у
        { 0xD1, 0x84, "f" },    // ф
        { 0xD1, 0x85, "kh" },   // х
        { 0xD1, 0x86, "ts" },   // ц
        { 0xD1, 0x87, "ch" },   // ч
        { 0xD1, 0x88, "sh" },   // ш
        { 0xD1, 0x89, "shch" }, // щ
        { 0xD1, 0x8A, "" },     // ъ
        { 0xD1, 0x8B, "y" },    // ы
        { 0xD1, 0x8C, "" },     // ь
        { 0xD1, 0x8D, "e" },    // э
        { 0xD1, 0x8E, "yu" },   // ю
        { 0xD1, 0x8F, "ya" },   // я

        { 0xD0, 0x81, "Yo" },   // Ё
        { 0xD1, 0x91, "yo" }    // ё
    };

    bool translated = false;
    char *out = dst;

    while (*src && (out - dst) < 254)
    {
        const unsigned char c1 = (unsigned char)src[0];
        const unsigned char c2 = (unsigned char)src[1];

        const char *replacement = NULL;

        for (unsigned int i = 0; i < sizeof(map) / sizeof(map[0]); ++i)
        {
            if (map[i].c1 == c1 && map[i].c2 == c2)
            {
                replacement = map[i].text;
                break;
            }
        }

        if (replacement != NULL)
        {
            translated = true;

            while (*replacement && (out - dst) < 254)
                *out++ = *replacement++;

            src += 2;
        }
        else
        {
            *out++ = *src++;
        }
    }

    *out = '\0';

    return translated;
}

void esPod::_applyTrackMetadata(const TrackMetadata *pending, byte direction)
{
    // always update track duration
    trackDuration = pending->duration;

    // check if metadata changed
    if (strcmp(pending->title, trackTitle) != 0 || strcmp(pending->album, albumName) != 0 || strcmp(pending->artist, artistName) != 0)
    {
        char transliteratedTitle[255];

        if (_translitTrackTitle && transliterateRussian(pending->title, transliteratedTitle)) {
            // russian track title => trackTitle = translit, artistName = pending->title, albumName = pending->artist
            ESP_LOGI(IPOD_TAG, "Original title: %s, transliterated title: %s", pending->title, transliteratedTitle);
            strcpy(trackTitle, transliteratedTitle);
            strcpy(artistName, pending->title);
            strcpy(albumName, pending->artist);
        } else {
            // nothing to translit
            strcpy(trackTitle, pending->title);
            strcpy(artistName, pending->artist);
            strcpy(albumName, pending->album);
        }

        byte _trackChangeAckPending = trackChangeAckPending;
        if (trackChangeAckPending > 0x00)
        {
            ESP_LOGD(IPOD_TAG,
                     "Artist+Album+Title+Duration +++ ACK Pending "
                     "0x%x\n\tPending duration: %d",
                     trackChangeAckPending, platform::time_now_ms() - trackChangeTimestamp);
            // espod.L0x04_0x01_iPodAck(iPodAck_OK, espod.trackChangeAckPending);
            if (trackChangeAckPending == 0x11)
            {
                L0x03::_0x00_iPodAck(this, iPodAck_OK, trackChangeAckPending);
            }
            else
            {
                L0x04::_0x01_iPodAck(this, iPodAck_OK, trackChangeAckPending);
            }
            trackChangeAckPending = 0x00;
            ESP_LOGD(IPOD_TAG, "trackChangeAckPending reset to 0x00");
        }

        ESP_LOGD(IPOD_TAG, "Artist+Album+Title+Duration : True -> False");
        // Inform the car
        if (playStatusNotificationState == NOTIF_ON && currentTrackIndex != INVALID_TRACK_NUM)
        {
#if TOTAL_NUM_TRACKS == 3
            // force Audi MMI to redraw track's information
            if (_trackChangeAckPending == 0x00)
            {
                trackChangeTimestamp = platform::time_now_ms();
                L0x04::_0x27_PlayStatusNotification(this, 0x01, direction == BROWSE_DIRECTION_PREV ? 0 : TOTAL_NUM_TRACKS - 1);
            }
            pendingTrackIndex = START_INDEX;
            TimerCallbackMessage msg = { .cmdID = 0x01, .targetLingo = 0x27 };
            scheduleNotification(&msg, TRACK_CHANGE_NOTIFICATION_TIMEOUT);
            trackChangeCompletedTimestamp = platform::time_now_ms() + TRACK_CHANGE_NOTIFICATION_TIMEOUT;
#else
            L0x04::_0x27_PlayStatusNotification(this, 0x01, currentTrackIndex != INVALID_TRACK_NUM ? currentTrackIndex : START_INDEX);
#endif
        }
    }
}

void esPod::scheduleNotification(TimerCallbackMessage *msg, uint32_t delay)
{
    if (_pendingStatusNotificationCmdId == NO_PENDING_STATUS_NOTIFICATION) {
        _pendingStatusNotificationCmdId = msg->cmdID;
        ESP_LOGI(IPOD_TAG, "Schedule status notification 0x%02x", msg->cmdID);

        TickType_t delay_ticks = pdMS_TO_TICKS(delay);
        xTimerChangePeriod(_notificationTimer, delay_ticks == 0 ? 1 : delay_ticks, 0);
    } else {
        ESP_LOGE(IPOD_TAG, "Schedule status notification 0x%02x failed, pending 0x%02x notification", msg->cmdID, _pendingStatusNotificationCmdId);
    }
}

void esPod::firePbCmdTimer(uint8_t pbCmd)
{
    if (pbCmd == PB_CMD_SEEK_FF || pbCmd == PB_CMD_SEEK_RW)
    {
        if (_seekMode == SeekMode::FastForwardRewindPressHoldRelease) {
            if (_pbCmd == pbCmd) return;

            if (_btSource) {
                if (_pbCmd == PB_CMD_SEEK_FF) _btSource->endFastForward();
                else if (_pbCmd == PB_CMD_SEEK_RW) _btSource->endRewind();
            }
        }
        _pbCmd = pbCmd;
        if (_seekMode == SeekMode::FastForwardRewindPressHoldRelease) {
            _pbCmdTickCount = 0;
            if (_btSource) {
                if (pbCmd == PB_CMD_SEEK_FF) _btSource->beginFastForward();
                else _btSource->beginRewind();
            }
        }
        if (xTimerIsTimerActive(_pbCmdTimer) != pdTRUE) {
            ESP_LOGI(IPOD_TAG, "Start pbCmd timer");
            xTimerStart(_pbCmdTimer, 0);
        }
    }
    else
    {
        if (_seekMode == SeekMode::FastForwardRewindPressHoldRelease) {
            if (_btSource) {
                if (_pbCmd == PB_CMD_SEEK_FF) _btSource->endFastForward();
                else if (_pbCmd == PB_CMD_SEEK_RW) _btSource->endRewind();
            }
        }
        _pbCmd = 0x00;
        if (xTimerIsTimerActive(_pbCmdTimer) == pdTRUE) {
            ESP_LOGI(IPOD_TAG, "Stop pbCmd timer");
            xTimerStop(_pbCmdTimer, 0);
        }
    }
}

namespace
{
    const char *seekModeName(SeekMode mode)
    {
        switch (mode)
        {
        case SeekMode::VolumeClick:
            return "volume";
        case SeekMode::FastForwardRewindClick:
            return "fast_forward/rewind";
        case SeekMode::FastForwardRewindPressHoldRelease:
            return "fast_forward/rewind press/hold/release";
        case SeekMode::MaxMode:
            return "maxmode";
        }
        return "unknown";
    }
}

void esPod::loadSettingsFromStorage()
{
    _seekMode = static_cast<SeekMode>(storage::getInt(SettingsKeys::SeekMode, static_cast<int>(SEEK_MODE_DEFAULT)));
    ESP_LOGI(IPOD_TAG, "Loaded settings: seekMode=%d (%s)", static_cast<int>(_seekMode), seekModeName(_seekMode));
    _usePeerName = storage::getBool(SettingsKeys::UsePeerName, USE_PEER_NAME_DEFAULT);
    ESP_LOGI(IPOD_TAG, "Loaded settings: usePeerName=%d", _usePeerName);
    _name = storage::getString(SettingsKeys::esPodName, ESPIPOD_NAME);
    ESP_LOGI(IPOD_TAG, "Loaded settings: esPodName=%s", _name.c_str());
    _suspendTimeoutSec = storage::getInt(SettingsKeys::SuspendTimeoutSec, SUSPEND_TIMEOUT_S_DEFAULT);
    ESP_LOGI(IPOD_TAG, "Loaded settings: suspendTimeoutSec=%lu", (unsigned long)_suspendTimeoutSec);
    _translitTrackTitle = storage::getBool(SettingsKeys::TranslitTrackTitle, TRANSLIT_TRACK_TITLE_DEFAULT);
    ESP_LOGI(IPOD_TAG, "Loaded settings: translitTrackTitle=%d", _translitTrackTitle);
}

void esPod::setShuffle(byte newStatus)
{
    if (newStatus != shuffleStatus)
    {
        uint32_t now = platform::time_now_ms();
        // Mode-switch gesture (see esPod_conf.h): MODE_SWITCH_GESTURE_
        // TOGGLE_COUNT rapid toggles in a row (gap between consecutive
        // toggles, not time since the first) boots into AP/web-UI mode.
        // Fires at most once per gesture, since there is nothing else
        // listening on the way to the threshold.
        if (_lastModeSwitchToggleTimestamp != INVALID_TIMESTAMP &&
            (now - _lastModeSwitchToggleTimestamp) < MODE_SWITCH_GESTURE_WINDOW_MS)
        {
            _modeSwitchToggleCount++;
        }
        else
        {
            _modeSwitchToggleCount = 1;
        }
        _lastModeSwitchToggleTimestamp = now;

        if (_modeSwitchToggleCount >= MODE_SWITCH_GESTURE_TOGGLE_COUNT)
        {
            ESP_LOGI(IPOD_TAG, "Shuffle gesture: rebooting into AP/web-UI mode");
            _modeSwitchToggleCount = 0;
            storage::setBool(SettingsKeys::BootAp, true);
            platform::system_restart();
        }
    }

    shuffleStatus = newStatus;
}

void esPod::setSeekMode(SeekMode mode)
{
    // Leaving PressHoldRelease mid-hold must not strand the peer with a
    // PRESSED that never gets its RELEASED - send it here before the mode
    // actually changes, so every caller (not just the Shuffle gesture) is
    // covered, not just cycleSeekMode().
    if (_seekMode == SeekMode::FastForwardRewindPressHoldRelease && _seekMode != mode) {
        if (_btSource) {
            if (_pbCmd == PB_CMD_SEEK_FF) _btSource->endFastForward();
            else if (_pbCmd == PB_CMD_SEEK_RW) _btSource->endRewind();
        }
    }
    _seekMode = mode;
    storage::setInt(SettingsKeys::SeekMode, static_cast<int>(mode));
}

void esPod::cycleSeekMode()
{
    uint8_t next = (static_cast<uint8_t>(_seekMode) + 1) % SEEK_MODE_COUNT;
    setSeekMode(static_cast<SeekMode>(next));
    ESP_LOGW(IPOD_TAG, "Seek mode changed to: %s", seekModeName(_seekMode));
}

#pragma endregion