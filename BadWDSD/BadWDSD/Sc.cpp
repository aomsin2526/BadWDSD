#include "Include.hpp"

bool scIsInited = false;
bool scIsReadyForUser = false;
struct ScContext_s scContext;

recursive_mutex_t scMutex;

class ScMutexHolder
{
public:
    ScMutexHolder()
    {
        recursive_mutex_enter_blocking(&scMutex);
    };

    ~ScMutexHolder()
    {
        recursive_mutex_exit(&scMutex);
    };
};

#define SC_MUTEX_HOLDER ScMutexHolder mutexHolder

void Sc_RxFn()
{
    SC_MUTEX_HOLDER;

    if (!Sc_IsInited())
        return;

    while (uart_is_readable(scContext.uartId))
    {
        char ch = uart_getc(scContext.uartId);

        if (ch == 0)
            continue;

        bool isNewline = (ch == '\n');

        scContext.rxBuf[scContext.rxBufCurLen] = ch;
        ++scContext.rxBufCurLen;
        scContext.rxBuf[scContext.rxBufCurLen] = 0;

        bool trigger = false;

        if (isNewline)
        {
            if (strstr(scContext.rxBuf, "XDR Link successfully"))
                trigger = true;

#if IS_EMMC
            if (trigger)
            {
                scContext.emmcTriggerCounter = 0;
                trigger = false;
            }

            if (strstr(scContext.rxBuf, "[INFO]: flash format 1"))
            {
                ++scContext.emmcTriggerCounter;

                if (scContext.emmcTriggerCounter == 3)
                    trigger = true;
            }
#endif

            if (trigger)
                scContext.trigger = true;

            bool xdrInitFail = false;

            if (strstr(scContext.rxBuf, "XDR Link not"))
                xdrInitFail = true;

            if (xdrInitFail)
                scContext.xdrInitFail = true;

            bool success = false;

            if (strstr(scContext.rxBuf, "BadWDSD"))
                success = true;

            if (success)
                scContext.success = true;

            bool shutdownSuccess = false;

            if (strstr(scContext.rxBuf, "(PowerOff State)") && !strstr(scContext.rxBuf, "(Fatal)"))
                shutdownSuccess = true;

            if (shutdownSuccess)
                scContext.shutdownSuccess = true;

            bool bringupSuccess = false;

            if (strstr(scContext.rxBuf, "Bringup"))
                bringupSuccess = true;

            if (bringupSuccess)
                scContext.bringupSuccess = true;

            bool needReboot = false;

            if (strstr(scContext.rxBuf, "Wake source is BT!"))
                needReboot = true;

            if (strstr(scContext.rxBuf, "(PowerOff State) (Fatal)"))
                needReboot = true;

            if (strstr(scContext.rxBuf, "[ERROR]:"))
                needReboot = true;

            if (needReboot)
                scContext.needReboot = true;

            if (strstr(scContext.rxBuf, "GLITCH MODE") && !Sc_IsGlitchMode())
            {
                PrintLog("Entering glitch mode...\n");

                DebugUart_Uninit();
                Sb_Init();
                DebugUart_Init(false);

                scContext.isGlitchMode = true;
            }
        }

        bool reset = false;

        if (scContext.autoReset && ((get_time_in_ms() - scContext.lastScTxTimeInMs) > 5000))
        {
#if SC_IS_SW
            if (strstr(scContext.rxBuf, "OK 00000000:3A"))
#else
            if (strstr(scContext.rxBuf, "[mullion]$"))
#endif
                reset = true;
        }

        if (reset)
            watchdog_reboot(0, 0, 0);

        if (strstr(scContext.rxBuf, "[mullion]$ "))
        {
            scContext.rxBufCurLen = 0;
            scContext.rxBuf[scContext.rxBufCurLen] = 0;
        }

        if (isNewline || (scContext.rxBufCurLen >= (SC_RXBUF_SIZE - 1)))
        {
            struct Sc_SendCommandContext_s *ctx = scContext.sendCommandCtx;
            bool ctx_done = false;

            if (ctx != NULL)
            {
                // PrintLog("rxBuf = %s", scContext.rxBuf);
                // PrintLog("expectedResponse = %s", ctx->expectedResponse);

                if ((strlen(ctx->expectedResponse) == 0) || strstr(scContext.rxBuf, ctx->expectedResponse))
                {
                    // PrintLog("strstr ok!\n");

                    strcpy(ctx->response, scContext.rxBuf);
                    ctx->responseLen = scContext.rxBufCurLen;

                    scContext.sendCommandCtx = NULL;
                    sync();

                    ctx_done = true;
                }
            }

            if ((scContext.rxBufCurLen >= 2) && !strstr(scContext.rxBuf, "#!:4"))
            {
                PrintLog("Sc_Rx: ");

                --scContext.rxBufCurLen;
                scContext.rxBuf[scContext.rxBufCurLen] = 0;

                --scContext.rxBufCurLen;
                scContext.rxBuf[scContext.rxBufCurLen] = '\n';

                PrintLog("%s", scContext.rxBuf);
            }

            scContext.rxBufCurLen = 0;
            scContext.rxBuf[scContext.rxBufCurLen] = 0;

            if (ctx_done)
            {
                ctx->done = true;
                sync();
            }
        }
    }
}

void Sc_Thread()
{
    if (get_core_num() != 1)
        dead();

    SC_MUTEX_HOLDER;

    if (!Sc_IsInited())
        return;

    Sc_RxFn();
}

bool Sc_IsInited()
{
    return scIsInited;
}

bool Sc_IsReadyForUser()
{
    return scIsReadyForUser;
}

bool Sc_GetScLite()
{
    return !Gpio_GetOnce(SC_LITE_PIN_ID);
}

bool Sc_GetScBanksel()
{
    return !Gpio_GetOnce(SC_BANKSEL_PIN_ID);
}

struct Sc_SendCommandContext_s cmdCtx;

WORD sc2tb_key_schedule[60];
uint64_t sc2tb_key[2];

WORD tb2sc_key_schedule[60];
uint64_t tb2sc_key[2];

void Sc_Init()
{
    if (get_core_num() != 0)
        dead();

    if (Sc_IsInited())
        dead();

    scContext.uartId = uart0;

    scContext.rxBufCurLen = 0;
    scContext.rxBuf[0] = 0;

#if IS_EMMC
    scContext.emmcTriggerCounter = 0;
#endif

    scContext.trigger = false;
    scContext.xdrInitFail = false;

    scContext.success = false;
    scContext.shutdownSuccess = false;
    scContext.bringupSuccess = false;

    scContext.needReboot = false;

    scContext.isGlitchMode = false;

    scContext.sendCommandCtx = NULL;

    scContext.lastScTxTimeInMs = 0;

    scContext.autoReset = true;

    Uart_Init(scContext.uartId, SC_UART_BAUD, true, SC_UART_RX_PIN_ID, true, SC_UART_TX_PIN_ID);

    scIsInited = true;

    {
        PrintLog("SC Auth...\n");

        //

        sprintf(cmdCtx.cmd, "somejunk");

#if SC_IS_SW
        sprintf(cmdCtx.expectedResponse, "NG F");
#else
        sprintf(cmdCtx.expectedResponse, "Unknown Command");
#endif

        Sc_SendCommand(&cmdCtx);

        //

        uint64_t iv[2];

        iv[0] = swap_uint64(0x0);
        iv[1] = swap_uint64(0x0);

        // 71f03f184c01c5ebc3f6a22a42ba9525

        sc2tb_key[0] = swap_uint64(0x71f03f184c01c5eb);
        sc2tb_key[1] = swap_uint64(0xc3f6a22a42ba9525);

        aes_key_setup((BYTE *)sc2tb_key, sc2tb_key_schedule, 128);

        // 907e730f4d4e0a0b7b75f030eb1d9d36

        tb2sc_key[0] = swap_uint64(0x907e730f4d4e0a0b);
        tb2sc_key[1] = swap_uint64(0x7b75f030eb1d9d36);

        aes_key_setup((BYTE *)tb2sc_key, tb2sc_key_schedule, 128);

        //

        {

#if SC_IS_SW
            PrintLog("SC is SW\n");
#else
            PrintLog("SC is CXRF\n");
#endif

#if SC_IS_SW

            {
                sprintf(cmdCtx.cmd, "SETCMDLONG FF FF");
                sprintf(cmdCtx.expectedResponse, "OK 00000000");

                Sc_SendCommand(&cmdCtx);

                // PrintLog("responseLen = %u\n", cmdCtx.responseLen);
                // PrintLog("response = %s", cmdCtx.response);
            }

#else

            {
                sprintf(cmdCtx.cmd, "scopen");
                sprintf(cmdCtx.expectedResponse, "SC_READY");

                Sc_SendCommand(&cmdCtx);

                // PrintLog("responseLen = %u\n", cmdCtx.responseLen);
                // PrintLog("response = %s", cmdCtx.response);
            }

#endif

            {

#if SC_IS_SW
                sprintf(cmdCtx.cmd, "AUTH1 10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
                sprintf(cmdCtx.expectedResponse, "OK 00000000 10100000FFFFFFFF0000000000000000");
#else
                sprintf(cmdCtx.cmd, "10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
                sprintf(cmdCtx.expectedResponse, "10100000FFFFFFFF0000000000000000");
#endif

                Sc_SendCommand(&cmdCtx);

                //PrintLog("responseLen = %u\n", cmdCtx.responseLen);
                //PrintLog("response = %s", cmdCtx.response);

#if SC_IS_SW
                if (cmdCtx.responseLen != 144)
#else
                if (cmdCtx.responseLen != 130)
#endif
                {
                    PrintLog("bad responseLen!!!\n");
                    dead();
                }

                uint8_t auth1r[64];

                for (uint32_t i = 0; i < 64; ++i)
                {
                    uint32_t ii = (i * 2);

#if SC_IS_SW
                    ii += 12;
#endif

                    char str[3];

                    str[0] = cmdCtx.response[ii];
                    str[1] = cmdCtx.response[(ii + 1)];
                    str[2] = 0;

                    uint32_t val;
                    sscanf(str, "%x", &val);

                    uint8_t *valx = (uint8_t *)&val;
                    auth1r[i] = valx[0];

                    // PrintLog("%02X", (uint32_t)auth1r[i]);
                }

                // PrintLog("\n");

                uint8_t data[48];
                aes_decrypt_cbc(&auth1r[16], 48, data, sc2tb_key_schedule, 128, (BYTE *)iv);

                //PrintLog("data = ");

                //for (uint32_t i = 0; i < 48; ++i)
                //    PrintLog("%02X", (uint32_t)data[i]);

                //PrintLog("\n");

                uint8_t new_data[48];
                memset(new_data, 0, 48);

                memcpy(&new_data[0], &data[8], 8);
                memcpy(&new_data[8], &data[0], 8);

                //PrintLog("new_data = ");

                //for (uint32_t i = 0; i < 48; ++i)
                //    PrintLog("%02X", (uint32_t)new_data[i]);

                //PrintLog("\n");

                uint8_t auth2r[64];
                memset(auth2r, 0, 64);

                aes_encrypt_cbc(&new_data[0], 48, &auth2r[16], tb2sc_key_schedule, 128, (BYTE *)iv);

                auth2r[0] = 0x10;
                auth2r[1] = 0x01;

                //PrintLog("auth2r = ");

                //for (uint32_t i = 0; i < 64; ++i)
                //    PrintLog("%02X", (uint32_t)auth2r[i]);

                //PrintLog("\n");

                char auth2r_str[256];

                for (uint32_t i = 0; i < 64; ++i)
                {
                    uint32_t ii = (i * 2);

                    char str[3];
                    sprintf(str, "%02X", (uint32_t)auth2r[i]);

                    auth2r_str[ii] = str[0];
                    auth2r_str[(ii + 1)] = str[1];
                }

                auth2r_str[128] = 0;

#if SC_IS_SW

                {
                    sprintf(cmdCtx.cmd, "SETCMDLONG FF FF");
                    sprintf(cmdCtx.expectedResponse, "OK 00000000");

                    Sc_SendCommand(&cmdCtx);

                    // PrintLog("responseLen = %u\n", cmdCtx.responseLen);
                    // PrintLog("response = %s", cmdCtx.response);
                }

#endif

                {
#if SC_IS_SW
                    sprintf(cmdCtx.cmd, "AUTH2 %s", auth2r_str);
                    sprintf(cmdCtx.expectedResponse, "OK 00000000");
#else
                    sprintf(cmdCtx.cmd, "%s", auth2r_str);
                    sprintf(cmdCtx.expectedResponse, "SC_SUCCESS");
#endif

                    // PrintLog("xxx = %s\n", cmdCtx.expectedResponse);

                    Sc_SendCommand(&cmdCtx);
                }
            }
        }

        PrintLog("SC Auth success!\n");

        {
            bool banksel = Sc_GetScBanksel();
            bool lite = Sc_GetScLite();

#if SC_IS_SW

            // Sc_Tx: w 1211 03:DF
            // Sc_Rx: # addr=00001211 num=01 val=03:B1
            // Sc_Rx: OK 00000000:3A

            // modchip v2
            {
                sprintf(cmdCtx.cmd, "w f10 02");
                sprintf(cmdCtx.expectedResponse, "OK 00000000");

                Sc_SendCommand(&cmdCtx);
            }

            // flash_type
            {
#if IS_EMMC
                sprintf(cmdCtx.cmd, "w f07 67"); // emmc
#else
                sprintf(cmdCtx.cmd, "w f07 ff"); // nor
#endif
                sprintf(cmdCtx.expectedResponse, "OK 00000000");

                Sc_SendCommand(&cmdCtx);
            }

            if (banksel)
            {
#if IS_EMMC

                {
                    sprintf(cmdCtx.cmd, "w f02 02");
                    sprintf(cmdCtx.expectedResponse, "OK 00000000");

                    Sc_SendCommand(&cmdCtx);
                }

#else

                // clear request_os_bank_indicator
                {
                    sprintf(cmdCtx.cmd, "w f02 ff");
                    sprintf(cmdCtx.expectedResponse, "OK 00000000");

                    Sc_SendCommand(&cmdCtx);
                }

                {
                    sprintf(cmdCtx.cmd, "w 1224 00");
                    sprintf(cmdCtx.expectedResponse, "OK 00000000");

                    Sc_SendCommand(&cmdCtx);
                }

#endif
            }

            {
                sprintf(cmdCtx.cmd, "w 1211 03");
                sprintf(cmdCtx.expectedResponse, "OK 00000000");

                Sc_SendCommand(&cmdCtx);
            }

            {
                sprintf(cmdCtx.cmd, "w f00 %s", lite ? "01" : "00");
                sprintf(cmdCtx.expectedResponse, "OK 00000000");

                Sc_SendCommand(&cmdCtx);
            }

#else

            // Sc_Tx: w 48c24 00
            // Sc_Rx: [mullion]$ w 48c24 00
            // Sc_Rx: w complete!

            // modchip v2
            {
                sprintf(cmdCtx.cmd, "w 3010 02");
                sprintf(cmdCtx.expectedResponse, "w complete!");

                Sc_SendCommand(&cmdCtx);
            }

            // flash_type
            {
                sprintf(cmdCtx.cmd, "w 3007 ff"); // nor
                sprintf(cmdCtx.expectedResponse, "w complete!");

                Sc_SendCommand(&cmdCtx);
            }

            if (banksel)
            {
                // clear request_os_bank_indicator
                {
                    sprintf(cmdCtx.cmd, "w 3002 ff");
                    sprintf(cmdCtx.expectedResponse, "w complete!");

                    Sc_SendCommand(&cmdCtx);
                }

                {
                    sprintf(cmdCtx.cmd, "w 48c24 00");
                    sprintf(cmdCtx.expectedResponse, "w complete!");

                    Sc_SendCommand(&cmdCtx);
                }
            }

            {
                sprintf(cmdCtx.cmd, "w 48c11 03");
                sprintf(cmdCtx.expectedResponse, "w complete!");

                Sc_SendCommand(&cmdCtx);
            }

            {
                sprintf(cmdCtx.cmd, "w 3000 %s", lite ? "01" : "00");
                sprintf(cmdCtx.expectedResponse, "w complete!");

                Sc_SendCommand(&cmdCtx);
            }

#endif

            if (banksel)
            {
                Led_SetBlinkIntervalInMs(100);
                Led_SetStatus(LED_STATUS_BLINK);

                while (1)
                {
                    busy_wait_ms(1000);

                    Sc_Puts("shutdown");
                }
            }
        }
    }

    scIsReadyForUser = true;
}

bool Sc_GetTrigger()
{
    return scContext.trigger;
}

void Sc_ClearTrigger()
{
    scContext.trigger = false;
}

bool Sc_GetXdrInitFail()
{
    return scContext.xdrInitFail;
}

void Sc_ClearXdrInitFail()
{
    scContext.xdrInitFail = false;
}

bool Sc_GetSuccess()
{
    return scContext.success;
}

void Sc_ClearSuccess()
{
    scContext.success = false;
}

bool Sc_GetShutdownSuccess()
{
    return scContext.shutdownSuccess;
}

void Sc_ClearShutdownSuccess()
{
    scContext.shutdownSuccess = false;
}

bool Sc_GetBringupSuccess()
{
    return scContext.bringupSuccess;
}

void Sc_ClearBringupSuccess()
{
    scContext.bringupSuccess = false;
}

bool Sc_GetNeedReboot()
{
    return scContext.needReboot;
}

void Sc_ClearNeedReboot()
{
    scContext.needReboot = false;
}

void Sc_SetAutoReset(bool val)
{
    scContext.autoReset = val;
}

bool Sc_IsGlitchMode()
{
    return scContext.isGlitchMode;
}

void Sc_CheckIsInited()
{
    if (!Sc_IsInited())
    {
        PrintLog("Sc is not inited!, dead!\n");
        dead();
        return;
    }
}

void Sc_Puts(const char *cmd)
{
    SC_MUTEX_HOLDER;

    Sc_CheckIsInited();

    size_t cmd_StrLen = strlen(cmd);

    if (cmd_StrLen == 0)
        return;

    size_t cmd_StrLenToSend = cmd_StrLen;

    // find \r or \n

    {
        size_t i = 0;

        while (1)
        {
            char c = cmd[i];

            if ((c == '\r') || (c == '\n'))
            {
                cmd_StrLenToSend = i;
                break;
            }

            ++i;

            if (i == cmd_StrLen)
                break;
        }
    }

    if (cmd_StrLenToSend == 0)
        return;

    if (cmd_StrLenToSend > (SC_TXBUF_SIZE - 1))
    {
        PrintLog("cmd_StrLenToSend too big!\n");
        dead();
        return;
    }

    uint32_t checksum = 0;

    PrintLog("Sc_Tx: ");

    {
        size_t i = 0;

        while (1)
        {
            char c = cmd[i];

            PrintLog("%c", c);
            Uart_Putc(scContext.uartId, c);
            checksum += c;

            ++i;

            if (i == cmd_StrLenToSend)
                break;
        }
    }

    checksum %= 0x100;

#if SC_IS_SW
    {
        char str[16];
        sprintf(str, ":%02X", (uint32_t)checksum);

        PrintLog(str);
        Uart_Puts(scContext.uartId, str);
    }
#endif

    PrintLog("\n");
    Uart_Puts(scContext.uartId, "\r\n");

    scContext.lastScTxTimeInMs = get_time_in_ms();
}

// Can only be called from main core
void Sc_SendCommand(struct Sc_SendCommandContext_s *ctx)
{
    if (get_core_num() != 0)
        dead();

    Sc_CheckIsInited();

    ctx->done = false;
    sync();

    {
        SC_MUTEX_HOLDER;

        scContext.sendCommandCtx = ctx;
        sync();

        Sc_Puts(ctx->cmd);
    }

    uint64_t t1 = get_time_in_ms();

    while (!ctx->done)
    {
        uint64_t t2 = get_time_in_ms();

        if ((t2 - t1) > 2000)
            watchdog_reboot(0, 0, 0);
    }
}