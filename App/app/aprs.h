/* Compact resident APRS service: RX, and beacon/ACK scheduling.
 *
 * APRS 1200 bauds / AX.25 UI-frame receiver, as in the UV-K1 (Armel F4HWN), which samples the
 * received audio. The TK11 has no such input: the data modem of its BK4829 gives the bits. It
 * works in the BACKGROUND: TIMER0 collects the modem's words and radio flags, and
 * CheckRadioInterrupts() processes them in the main loop. Decode runs on the current VFO /
 * channel while the radio is used normally. Set the channel to the APRS frequency in FM
 * (e.g. 144.800 MHz) first.
 *
 * Every frame goes to the APRS log, two sectors of the flash. The APRS overlay app shows that
 * log and keeps this receiver running while it is open, through the aprs_ctl service (API
 * level 5, APP_APRS_*). The service also detects direct messages, and can auto-ACK them or
 * continue the app's saved beacon interval in the background: the app sends the frames.
 */
#ifndef APP_APRS_H
#define APP_APRS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef ENABLE_FEAT_F4HWN_APRS

extern bool gAprsRxActive;     /* true while background RX is armed */
extern bool gAprsAutoListen;   /* saved setting (menu AprsRx): listen from power-on */

void APRS_Init(void);              /* load the saved options and the log, once at boot */
void APRS_SetAutoListen(bool on);  /* menu: save the setting and apply it now */
bool APRS_GetAutoAck(void);        /* menu: acknowledge numbered direct messages */
void APRS_SetAutoAck(bool on);
bool APRS_GetBackgroundBeacon(void); /* menu: use APRS's saved interval when closed */
void APRS_SetBackgroundBeacon(bool on);
void APRS_LoadSetting(void);       /* the active config bank's options, applied now */
void APRS_RxStart(void);     /* arm background RX on the current VFO */
void APRS_RxStop(void);      /* disarm the modem, before a transmission too */
void APRS_Suspend(void);     /* an overlay app runs: stop RX */
void APRS_Resume(bool rearm_beacon); /* app returned; true only for visible APRS */
void APRS_BgPoll(void);      /* watch the modem; call from main loop */
bool APRS_IsBusy(void);      /* a plausible preamble/frame is being decoded */
bool APRS_KeepModem(void);   /* leave a fixed FM receiver running across squelch edges */
void APRS_BeforeSetup(void);            /* RADIO_SetupRegisters() begins: the end of a frame */
void APRS_OnSetup(uint16_t mask);       /* and ends: writes REG_3F */
void APRS_OnModulation(void);           /* from RADIO_SetModulation(), once done */
uint16_t APRS_PollRadio(void);         /* consume modem data, return other radio flags */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
void APRS_AppSlotsChanged(void); /* invalidate the cached APRS app slot */
int32_t APRS_Ctl(uint8_t op, uint32_t arg, void *out);   /* the aprs_ctl service */
uint8_t APRS_Unread(void);   /* frames logged since APRS RX last polled and still in
                                the log, 99 at most; 0 without APRS RX installed
                                (status bar) */
uint8_t APRS_MessageUnread(void); /* direct messages for us since APRS RX was opened */
void ACTION_Aprs(void);      /* side-key action wrapper, defined in action.c */
#endif

#else

static inline void APRS_BgPoll(void) {}   /* no-op when the feature is disabled */

#endif

#endif
