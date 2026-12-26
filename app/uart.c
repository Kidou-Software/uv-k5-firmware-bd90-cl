/* Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

#include <string.h>
#if !defined(ENABLE_OVERLAY)
#include "ARMCM0.h"
#endif
#if defined(ENABLE_FMRADIO)
#include "app/fm.h"
#endif
#include "app/uart.h"
#include "board.h"
#include "bsp/dp32g030/dma.h"
#include "bsp/dp32g030/gpio.h"
#include "driver/aes.h"
#include "driver/bk4819.h"
#include "driver/crc.h"
#include "driver/eeprom.h"
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "frequencies.h"
#include "radio.h"
#include "ui/ui.h"
#include "driver/uart.h"
#include "functions.h"
#include "misc.h"
#include "settings.h"
#if defined(ENABLE_OVERLAY)
#include "sram-overlay.h"
#endif
#include "version.h"

#ifdef ENABLE_UART_CAT
#include "../driver/system.h"
#include "external/printf/printf.h"
#endif

#define DMA_INDEX(x, y) (((x) + (y)) % sizeof(UART_DMA_Buffer))

typedef struct {
  uint16_t ID;
  uint16_t Size;
} Header_t;

typedef struct {
  uint8_t Padding[2];
  uint16_t ID;
} Footer_t;

typedef struct {
  Header_t Header;
  uint32_t Timestamp;
} CMD_0514_t;

typedef struct {
  Header_t Header;
  struct {
    char Version[16];
    bool bHasCustomAesKey;
    bool bIsInLockScreen;
    uint8_t Padding[2];
    uint32_t Challenge[4];
  } Data;
} REPLY_0514_t;

typedef struct {
  Header_t Header;
  uint16_t Offset;
  uint8_t Size;
  uint8_t Padding;
  uint32_t Timestamp;
} CMD_051B_t;

typedef struct {
  Header_t Header;
  struct {
    uint16_t Offset;
    uint8_t Size;
    uint8_t Padding;
    uint8_t Data[128];
  } Data;
} REPLY_051B_t;

typedef struct {
  Header_t Header;
  uint16_t Offset;
  uint8_t Size;
  bool bAllowPassword;
  uint32_t Timestamp;
  uint8_t Data[0];
} CMD_051D_t;

typedef struct {
  Header_t Header;
  struct {
    uint16_t Offset;
  } Data;
} REPLY_051D_t;

typedef struct {
  Header_t Header;
  struct {
    uint16_t RSSI;
    uint8_t ExNoiseIndicator;
    uint8_t GlitchIndicator;
  } Data;
} REPLY_0527_t;

typedef struct {
  Header_t Header;
  struct {
    uint16_t Voltage;
    uint16_t Current;
  } Data;
} REPLY_0529_t;

typedef struct {
  Header_t Header;
  uint32_t Response[4];
} CMD_052D_t;

typedef struct {
  Header_t Header;
  struct {
    bool bIsLocked;
    uint8_t Padding[3];
  } Data;
} REPLY_052D_t;

typedef struct {
  Header_t Header;
  uint32_t Timestamp;
} CMD_052F_t;

static const uint8_t Obfuscation[16] = {0x16, 0x6C, 0x14, 0xE6, 0x2E, 0x91,
                                        0x0D, 0x40, 0x21, 0x35, 0xD5, 0x40,
                                        0x13, 0x03, 0xE9, 0x80};

static union {
  uint8_t Buffer[256];
  struct {
    Header_t Header;
    uint8_t Data[252];
  };
} UART_Command;

static uint32_t Timestamp;
static uint16_t gUART_WriteIndex;
static bool bIsEncrypted = true;

static void SendReply(void *pReply, uint16_t Size) {
  Header_t Header;
  Footer_t Footer;
  uint8_t *pBytes;
  uint16_t i;

  if (bIsEncrypted) {
    pBytes = (uint8_t *)pReply;
    for (i = 0; i < Size; i++) {
      pBytes[i] ^= Obfuscation[i % 16];
    }
  }

  Header.ID = 0xCDAB;
  Header.Size = Size;
  UART_Send(&Header, sizeof(Header));
  UART_Send(pReply, Size);
  if (bIsEncrypted) {
    Footer.Padding[0] = Obfuscation[(Size + 0) % 16] ^ 0xFF;
    Footer.Padding[1] = Obfuscation[(Size + 1) % 16] ^ 0xFF;
  } else {
    Footer.Padding[0] = 0xFF;
    Footer.Padding[1] = 0xFF;
  }
  Footer.ID = 0xBADC;

  UART_Send(&Footer, sizeof(Footer));
}

static void SendVersion(void) {
  REPLY_0514_t Reply;

  Reply.Header.ID = 0x0515;
  Reply.Header.Size = sizeof(Reply.Data);
  strcpy(Reply.Data.Version, Version);
  Reply.Data.bHasCustomAesKey = bHasCustomAesKey;
  Reply.Data.bIsInLockScreen = bIsInLockScreen;
  Reply.Data.Challenge[0] = gChallenge[0];
  Reply.Data.Challenge[1] = gChallenge[1];
  Reply.Data.Challenge[2] = gChallenge[2];
  Reply.Data.Challenge[3] = gChallenge[3];

  SendReply(&Reply, sizeof(Reply));
}

static bool IsBadChallenge(const uint32_t *pKey, const uint32_t *pIn,
                           const uint32_t *pResponse) {
  uint8_t i;
  uint32_t IV[4];

  IV[0] = 0;
  IV[1] = 0;
  IV[2] = 0;
  IV[3] = 0;
  AES_Encrypt(pKey, IV, pIn, IV, true);
  for (i = 0; i < 4; i++) {
    if (IV[i] != pResponse[i]) {
      return true;
    }
  }

  return false;
}

static void CMD_0514(const uint8_t *pBuffer) {
  const CMD_0514_t *pCmd = (const CMD_0514_t *)pBuffer;

  Timestamp = pCmd->Timestamp;
#if defined(ENABLE_FMRADIO)
  gFmRadioCountdown = 4;
#endif
  GPIO_ClearBit(&GPIOB->DATA, GPIOB_PIN_BACKLIGHT);
  SendVersion();
}

static void CMD_051B(const uint8_t *pBuffer) {
  const CMD_051B_t *pCmd = (const CMD_051B_t *)pBuffer;
  REPLY_051B_t Reply;
  bool bLocked = false;

  if (pCmd->Timestamp != Timestamp) {
    return;
  }

#if defined(ENABLE_FMRADIO)
  gFmRadioCountdown = 4;
#endif
  memset(&Reply, 0, sizeof(Reply));
  Reply.Header.ID = 0x051C;
  Reply.Header.Size = pCmd->Size + 4;
  Reply.Data.Offset = pCmd->Offset;
  Reply.Data.Size = pCmd->Size;

  if (bHasCustomAesKey) {
    bLocked = gIsLocked;
  }

  if (!bLocked) {
    EEPROM_ReadBuffer(pCmd->Offset, Reply.Data.Data, pCmd->Size);
  }

  SendReply(&Reply, pCmd->Size + 8);
}

static void CMD_051D(const uint8_t *pBuffer) {
  const CMD_051D_t *pCmd = (const CMD_051D_t *)pBuffer;
  REPLY_051D_t Reply;
  bool bReloadEeprom;
  bool bIsLocked;

  if (pCmd->Timestamp != Timestamp) {
    return;
  }

  bReloadEeprom = false;

#if defined(ENABLE_FMRADIO)
  gFmRadioCountdown = 4;
#endif
  Reply.Header.ID = 0x051E;
  Reply.Header.Size = sizeof(Reply.Data);
  Reply.Data.Offset = pCmd->Offset;

  bIsLocked = bHasCustomAesKey;
  if (bHasCustomAesKey) {
    bIsLocked = gIsLocked;
  }

  if (!bIsLocked) {
    uint16_t i;

    for (i = 0; i < (pCmd->Size / 8U); i++) {
      uint16_t Offset = pCmd->Offset + (i * 8U);

      if (Offset >= 0x0F30 && Offset < 0x0F40) {
        if (!gIsLocked) {
          bReloadEeprom = true;
        }
      }

      if ((Offset < 0x0E98 || Offset >= 0x0EA0) || !bIsInLockScreen ||
          pCmd->bAllowPassword) {
        EEPROM_WriteBuffer(Offset, &pCmd->Data[i * 8U]);
      }
    }

    if (bReloadEeprom) {
      BOARD_EEPROM_Init();
    }
  }

  SendReply(&Reply, sizeof(Reply));
}

static void CMD_0527(void) {
  REPLY_0527_t Reply;

  Reply.Header.ID = 0x0528;
  Reply.Header.Size = sizeof(Reply.Data);
  Reply.Data.RSSI = BK4819_ReadRegister(BK4819_REG_67) & 0x01FF;
  Reply.Data.ExNoiseIndicator = BK4819_ReadRegister(BK4819_REG_65) & 0x007F;
  Reply.Data.GlitchIndicator = BK4819_ReadRegister(BK4819_REG_63);

  SendReply(&Reply, sizeof(Reply));
}

static void CMD_0529(void) {
  REPLY_0529_t Reply;

  Reply.Header.ID = 0x52A;
  Reply.Header.Size = sizeof(Reply.Data);
  // Original doesn't actually send current!
  BOARD_ADC_GetBatteryInfo(&Reply.Data.Voltage, &Reply.Data.Current);
  SendReply(&Reply, sizeof(Reply));
}

static void CMD_052D(const uint8_t *pBuffer) {
  const CMD_052D_t *pCmd = (const CMD_052D_t *)pBuffer;
  REPLY_052D_t Reply;
  bool bIsLocked;

#if defined(ENABLE_FMRADIO)
  gFmRadioCountdown = 4;
#endif
  Reply.Header.ID = 0x052E;
  Reply.Header.Size = sizeof(Reply.Data);

  bIsLocked = bHasCustomAesKey;

  if (!bIsLocked) {
    bIsLocked = IsBadChallenge(gCustomAesKey, gChallenge, pCmd->Response);
  }
  if (!bIsLocked) {
    bIsLocked = IsBadChallenge(gDefaultAesKey, gChallenge, pCmd->Response);
    if (bIsLocked) {
      gTryCount++;
    }
  }
  if (gTryCount < 3) {
    if (!bIsLocked) {
      gTryCount = 0;
    }
  } else {
    gTryCount = 3;
    bIsLocked = true;
  }
  gIsLocked = bIsLocked;
  Reply.Data.bIsLocked = bIsLocked;
  SendReply(&Reply, sizeof(Reply));
}

static void CMD_052F(const uint8_t *pBuffer) {
  const CMD_052F_t *pCmd = (const CMD_052F_t *)pBuffer;

  gEeprom.DUAL_WATCH = DUAL_WATCH_OFF;
  gEeprom.CROSS_BAND_RX_TX = CROSS_BAND_OFF;
  gEeprom.RX_CHANNEL = 0;
  gEeprom.DTMF_SIDE_TONE = false;
  gEeprom.VfoInfo[0].FrequencyReverse = false;
  gEeprom.VfoInfo[0].pRX = &gEeprom.VfoInfo[0].ConfigRX;
  gEeprom.VfoInfo[0].pTX = &gEeprom.VfoInfo[0].ConfigTX;
  gEeprom.VfoInfo[0].FREQUENCY_DEVIATION_SETTING = FREQUENCY_DEVIATION_OFF;
  gEeprom.VfoInfo[0].DTMF_PTT_ID_TX_MODE = PTT_ID_OFF;
  gEeprom.VfoInfo[0].DTMF_DECODING_ENABLE = false;
#if defined(ENABLE_NOAA)
  gIsNoaaMode = false;
#endif
  if (gCurrentFunction == FUNCTION_POWER_SAVE) {
    FUNCTION_Select(FUNCTION_FOREGROUND);
  }
  Timestamp = pCmd->Timestamp;
  GPIO_ClearBit(&GPIOB->DATA, GPIOB_PIN_BACKLIGHT);

  SendVersion();
}


// ---------------------------------------------------------------------------
// Commandes ajoutées (pilotage et analyse par le câble). Aucune ne peut émettre.
// ---------------------------------------------------------------------------

bool gRemoteSpectrumActive;

#define SWEEP_MAX 200

typedef struct {
  Header_t Header;
  uint8_t Key;
  uint8_t Ticks; // durée d'appui, en pas de 10 ms
} CMD_0601_t;

typedef struct {
  Header_t Header;
  uint8_t First; // première page (0 = ligne d'état, 1..7 = écran)
  uint8_t Count;
} CMD_0603_t;

typedef struct {
  Header_t Header;
  uint32_t Frequency; // en pas de 10 Hz
  uint8_t Modulation; // 0 = FM, 1 = AM, 0xFF = inchangée
} CMD_0605_t;

typedef struct {
  Header_t Header;
  uint32_t Start;
  uint32_t Step;
  uint16_t Count;
  uint8_t DelayMs;
} CMD_0607_t;

typedef struct {
  Header_t Header;
  struct {
    uint8_t Result; // 0 = fait, 1 = refusé
    uint8_t Value;
    uint16_t Padding;
  } Data;
} REPLY_ACK_t;

static union {
  struct {
    Header_t Header;
    uint8_t First;
    uint8_t Count;
    uint16_t Padding;
    uint8_t Pixels[8 * 128];
  } Screen;
  struct {
    Header_t Header;
    uint32_t Start;
    uint16_t Count;
    uint16_t Padding;
    uint8_t Rssi[SWEEP_MAX];
  } Sweep;
  struct {
    Header_t Header;
    uint32_t RxFrequency;
    uint32_t TxFrequency;
    uint16_t Rssi;
    uint8_t Noise;
    uint8_t Glitch;
    uint8_t IsAM;
    uint8_t Band;
    uint8_t Function;
    uint8_t Screen;
    uint8_t ChannelSave;
    uint8_t Spectrum;
    uint8_t Squelch;
    uint8_t Bandwidth;
  } Status;
} BigReply;

static void SendAck(uint16_t Id, uint8_t Result, uint8_t Value) {
  REPLY_ACK_t Reply;

  Reply.Header.ID = Id;
  Reply.Header.Size = sizeof(Reply.Data);
  Reply.Data.Result = Result;
  Reply.Data.Value = Value;
  Reply.Data.Padding = 0;
  SendReply(&Reply, sizeof(Reply));
}

static bool RadioIsBusy(void) {
  return gCurrentFunction == FUNCTION_TRANSMIT || gRemoteSpectrumActive;
}

// Appui sur une touche. Le PTT n'est pas accepté : il ne passe pas par le clavier.
static void CMD_0601(const uint8_t *pBuffer) {
  const CMD_0601_t *pCmd = (const CMD_0601_t *)pBuffer;
  const uint8_t Key = pCmd->Key;
  const bool Valid = Key <= KEY_F || Key == KEY_SIDE1 || Key == KEY_SIDE2;

  if (Valid && pCmd->Ticks) {
    gRemoteKey = (KEY_Code_t)Key;
    gRemoteKeyTicks = pCmd->Ticks;
  }
  SendAck(0x0602, !Valid, Key);
}

// Copie de l'écran, par pages de 128 octets (même format que l'écran lui-même).
static void CMD_0603(const uint8_t *pBuffer) {
  const CMD_0603_t *pCmd = (const CMD_0603_t *)pBuffer;
  uint8_t First = pCmd->First > 7 ? 7 : pCmd->First;
  uint8_t Count = pCmd->Count;
  uint8_t i;

  if (Count == 0 || First + Count > 8) {
    Count = 8 - First;
  }
  BigReply.Screen.Header.ID = 0x0604;
  BigReply.Screen.Header.Size = 4 + Count * 128;
  BigReply.Screen.First = First;
  BigReply.Screen.Count = Count;
  BigReply.Screen.Padding = 0;
  for (i = 0; i < Count; i++) {
    const uint8_t Page = First + i;
    memcpy(BigReply.Screen.Pixels + i * 128,
           Page == 0 ? gStatusLine : gFrameBuffer[Page - 1], 128);
  }
  SendReply(&BigReply.Screen, 8 + Count * 128);
}

// Change la fréquence de réception en direct, sans écrire dans la mémoire.
// Le décalage relais habituel s'applique à l'émission, comme au clavier.
static void CMD_0605(const uint8_t *pBuffer) {
  const CMD_0605_t *pCmd = (const CMD_0605_t *)pBuffer;
  const uint32_t Frequency = pCmd->Frequency;
  VFO_Info_t *pVfo = gRxVfo;
  uint8_t Band;

  for (Band = 0; Band < ARRAY_SIZE(FrequencyBandTable); Band++) {
    if (Frequency >= FrequencyBandTable[Band].lower &&
        Frequency <= FrequencyBandTable[Band].upper) {
      break;
    }
  }
  if (RadioIsBusy() || Band == ARRAY_SIZE(FrequencyBandTable)) {
    SendAck(0x0606, 1, 0);
    return;
  }
  pVfo->Band = Band;
  pVfo->ConfigRX.Frequency = Frequency;
  pVfo->FrequencyReverse = false;
  pVfo->pRX = &pVfo->ConfigRX;
  pVfo->pTX = &pVfo->ConfigTX;
  if (pCmd->Modulation < 2) {
    pVfo->IsAM = pCmd->Modulation;
  }
  RADIO_ApplyOffset(pVfo);
  RADIO_ConfigureSquelchAndOutputPower(pVfo);
  RADIO_SetupRegisters(true);
  gUpdateDisplay = true;
  SendAck(0x0606, 0, Band);
}

// Balayage : mesure le signal sur Count fréquences, puis revient à la fréquence d'écoute.
static void CMD_0607(const uint8_t *pBuffer) {
  const CMD_0607_t *pCmd = (const CMD_0607_t *)pBuffer;
  const uint16_t Count = pCmd->Count > SWEEP_MAX ? SWEEP_MAX : pCmd->Count;
  uint16_t i;

  if (RadioIsBusy()) {
    SendAck(0x0608, 1, 0);
    return;
  }
  GPIO_ClearBit(&GPIOC->DATA, GPIOC_PIN_AUDIO_PATH);
  for (i = 0; i < Count; i++) {
    const uint32_t f = pCmd->Start + pCmd->Step * i;
    uint16_t Reg;
    uint16_t Rssi;

    BK4819_PickRXFilterPathBasedOnFrequency(f);
    BK4819_SetFrequency(f);
    Reg = BK4819_ReadRegister(BK4819_REG_30);
    BK4819_WriteRegister(BK4819_REG_30, Reg & ~BK4819_REG_30_ENABLE_VCO_CALIB);
    BK4819_WriteRegister(BK4819_REG_30, Reg);
    SYSTEM_DelayMs(pCmd->DelayMs ? pCmd->DelayMs : 3);
    Rssi = BK4819_GetRSSI() >> 1;
    BigReply.Sweep.Rssi[i] = Rssi > 255 ? 255 : Rssi;
  }
  RADIO_SetupRegisters(true);
  BigReply.Sweep.Header.ID = 0x0608;
  BigReply.Sweep.Header.Size = 8 + Count;
  BigReply.Sweep.Start = pCmd->Start;
  BigReply.Sweep.Count = Count;
  BigReply.Sweep.Padding = 0;
  SendReply(&BigReply.Sweep, 12 + ((Count + 1) & ~1U));
}

// État : fréquence, mode, signal, ce que fait la radio, écran affiché.
static void CMD_0609(void) {
  BigReply.Status.Header.ID = 0x060A;
  BigReply.Status.Header.Size = sizeof(BigReply.Status) - sizeof(Header_t);
  BigReply.Status.RxFrequency = gRxVfo->pRX->Frequency;
  BigReply.Status.TxFrequency = gRxVfo->pTX->Frequency;
  BigReply.Status.Rssi = BK4819_ReadRegister(BK4819_REG_67) & 0x01FF;
  BigReply.Status.Noise = BK4819_ReadRegister(BK4819_REG_65) & 0x007F;
  BigReply.Status.Glitch = BK4819_ReadRegister(BK4819_REG_63);
  BigReply.Status.IsAM = gRxVfo->IsAM;
  BigReply.Status.Band = gRxVfo->Band;
  BigReply.Status.Function = gCurrentFunction;
  BigReply.Status.Screen = gScreenToDisplay;
  BigReply.Status.ChannelSave = gRxVfo->CHANNEL_SAVE;
  BigReply.Status.Spectrum = gRemoteSpectrumActive;
  BigReply.Status.Squelch = gEeprom.SQUELCH_LEVEL;
  BigReply.Status.Bandwidth = gRxVfo->CHANNEL_BANDWIDTH;
  SendReply(&BigReply.Status, sizeof(BigReply.Status));
}

uint64_t xtou64(const char *str) {
  uint64_t res = 0;
  char c;

  while ((c = *str++)) {
    char v = ((c & 0xF) + (c >> 6)) | ((c >> 3) & 0x8);
    res = (res << 4) | (uint64_t)v;
  }

  return res;
}

bool UART_IsCommandAvailable(void) {
  uint16_t DmaLength;
  uint16_t CommandLength;
  uint16_t Index;
  uint16_t TailIndex;
  uint16_t Size;
  uint16_t CRC;
  uint16_t i;

  DmaLength = DMA_CH0->ST & 0xFFFU;
  while (1) {
    if (gUART_WriteIndex == DmaLength) {
      return false;
    }

    while (gUART_WriteIndex != DmaLength &&
           UART_DMA_Buffer[gUART_WriteIndex] != 0xABU) {
      gUART_WriteIndex = DMA_INDEX(gUART_WriteIndex, 1);
    }

#ifdef ENABLE_UART_CAT
    char cmd[3];
    strncpy(cmd, (char *)UART_DMA_Buffer, 2);

    if (strncmp(cmd, "RR", 2) == 0) {
      BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_RED, true);
      SYSTEM_DelayMs(25);
      BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_RED, false);
      char Str[6];
      sprintf(Str, "%x\n", BK4819_ReadRegister(UART_DMA_Buffer[2]));
      UART_Send(Str, strlen(Str));
      return true;
    }
#endif

    if (gUART_WriteIndex == DmaLength) {
      return false;
    }

    if (gUART_WriteIndex < DmaLength) {
      CommandLength = DmaLength - gUART_WriteIndex;
    } else {
      CommandLength = (DmaLength + sizeof(UART_DMA_Buffer)) - gUART_WriteIndex;
    }
    if (CommandLength < 8) {
      return 0;
    }
    if (UART_DMA_Buffer[DMA_INDEX(gUART_WriteIndex, 1)] == 0xCD) {
      break;
    }
    gUART_WriteIndex = DMA_INDEX(gUART_WriteIndex, 1);
  }

  Index = DMA_INDEX(gUART_WriteIndex, 2);
  Size = (UART_DMA_Buffer[DMA_INDEX(Index, 1)] << 8) | UART_DMA_Buffer[Index];
  if (Size + 8 > sizeof(UART_DMA_Buffer)) {
    gUART_WriteIndex = DmaLength;
    return false;
  }
  if (CommandLength < Size + 8) {
    return false;
  }
  Index = DMA_INDEX(Index, 2);
  TailIndex = DMA_INDEX(Index, Size + 2);
  if (UART_DMA_Buffer[TailIndex] != 0xDC ||
      UART_DMA_Buffer[DMA_INDEX(TailIndex, 1)] != 0xBA) {
    gUART_WriteIndex = DmaLength;
    return false;
  }
  if (TailIndex < Index) {
    uint16_t ChunkSize = sizeof(UART_DMA_Buffer) - Index;

    memcpy(UART_Command.Buffer, UART_DMA_Buffer + Index, ChunkSize);
    memcpy(UART_Command.Buffer + ChunkSize, UART_DMA_Buffer, TailIndex);
  } else {
    memcpy(UART_Command.Buffer, UART_DMA_Buffer + Index, TailIndex - Index);
  }

  TailIndex = DMA_INDEX(TailIndex, 2);
  if (TailIndex < gUART_WriteIndex) {
    memset(UART_DMA_Buffer + gUART_WriteIndex, 0,
           sizeof(UART_DMA_Buffer) - gUART_WriteIndex);
    memset(UART_DMA_Buffer, 0, TailIndex);
  } else {
    memset(UART_DMA_Buffer + gUART_WriteIndex, 0, TailIndex - gUART_WriteIndex);
  }

  gUART_WriteIndex = TailIndex;

  if (UART_Command.Header.ID == 0x0514) {
    bIsEncrypted = false;
  }
  if (UART_Command.Header.ID == 0x6902) {
    bIsEncrypted = true;
  }

  if (bIsEncrypted) {
    for (i = 0; i < Size + 2; i++) {
      UART_Command.Buffer[i] ^= Obfuscation[i % 16];
    }
  }

  CRC = UART_Command.Buffer[Size] | (UART_Command.Buffer[Size + 1] << 8);
  if (CRC_Calculate(UART_Command.Buffer, Size) != CRC) {
    return false;
  }

  return true;
}

void UART_HandleCommand(void) {
  switch (UART_Command.Header.ID) {
  case 0x0514:
    CMD_0514(UART_Command.Buffer);
    break;

  case 0x051B:
    CMD_051B(UART_Command.Buffer);
    break;

  case 0x051D:
    CMD_051D(UART_Command.Buffer);
    break;

  case 0x051F:
    // Not implementing non-authentic command
    break;

  case 0x0521:
    // Not implementing non-authentic command
    break;

  case 0x0527:
    CMD_0527();
    break;

  case 0x0529:
    CMD_0529();
    break;

  case 0x052D:
    CMD_052D(UART_Command.Buffer);
    break;

  case 0x052F:
    CMD_052F(UART_Command.Buffer);
    break;

  case 0x0601:
    CMD_0601(UART_Command.Buffer);
    break;

  case 0x0603:
    CMD_0603(UART_Command.Buffer);
    break;

  case 0x0605:
    CMD_0605(UART_Command.Buffer);
    break;

  case 0x0607:
    CMD_0607(UART_Command.Buffer);
    break;

  case 0x0609:
    CMD_0609();
    break;

  case 0x05DD:
#if defined(ENABLE_OVERLAY)
    overlay_FLASH_RebootToBootloader();
#else
    NVIC_SystemReset();
#endif
    break;
  }
}
