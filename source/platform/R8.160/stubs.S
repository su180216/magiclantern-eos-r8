/** \file
 * Entry points into the firmware image.
 *
 * These are the functions that we can call from our tasks
 * in the Canon 1.5.0 firmware for the EOS R8
 *
 */
/*
 * Copyright (C) 2022 Magic Lantern Team
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the
 * Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301, USA.
 */

#include <stub.h>

/* All functions are Thumb. */


/** Startup **/
NSTUB(MAIN_FIRMWARE_ADDR,  firmware_entry)                  // also known as 2nd stage loader, boot2 or DryOS loader
THUMB_FN(0xE086971C,  dcache_clean)                         // call from firmware_entry(); in assembly: loop with MCR p15 c7,c10,1; DSB
THUMB_FN(0xE01537E4,  dcache_clean_multicore)
THUMB_FN(0xE08697F0,  icache_invalidate)                    // call from firmware_entry(); in assembly: loop with MCR p15 c7,c5,1; c7,c1,6; c7,c1,0; ISB
THUMB_FN(0xE01000F0,  cstart)                               // call from firmware_entry(); calls bzero32 and create_init_task(..., init_task, ...)
THUMB_FN(0xE086CA14,  bzero32)                              // call from cstart(); zeros out a data structure
THUMB_FN(0xE02B7970,  create_init_task)                     // call from cstart() only on core0; low-level DryOS initialization
THUMB_FN(0xE0100222,  init_task)                            // 2nd param to create_init_task(); xrefs strings like USER_MEM size checking, dmSetup, termDriverInit...

/** Startup - Digic X specials **/
THUMB_FN(0xE0005BD8,  fixup_boot_memory)                    // called from 1st stage loader, just before decision where to jump next.

/** Tasks **/
DATA_PTR(    0x1010,  current_interrupt)                    // verified at 0xE02F5D20 (0x1000 + 0x10) with "TASK Name:Interrupt"
DATA_PTR(    0x1028,  current_task)                         // verified in get_current_task_id (0xE04B2EC2): 0x1000 + 0x28
DATA_PTR(    0x4488,  task_max)                             // v15: max TCB slots (199) from 0xE011A3FE; 0x4484 is prio levels (34, 0xE04B2EF0)
THUMB_FN(0xE084C75A,  msleep)                               // argument is always multiple of 10
THUMB_FN(0xE086C27A,  _task_create)                         // Canon native task_create; ML callers use wrapper in function_overrides.c
THUMB_FN(0xE086C4EC,  task_create_ex)                       /* as task_create, but allows selecting CPU for task*/
THUMB_FN(0xE04B2B10,  create_task_internal)                 // (entry, arg, stack_ptr, stack_size, prio, flags=0, name)
THUMB_FN(0xE04B2C3A,  start_task_internal)                  // (task_id)

/** File I/O **/
THUMB_FN(0xE085284C, _FIO_OpenFile)                         // Storage::Storage.c Open
THUMB_FN(0xE0852A04, _FIO_CreateFile)                       // Storage::Storage.c Create
THUMB_FN(0xE0852D02, _FIO_RemoveFile)                       // Storage::Storage.c Remove
THUMB_FN(0xE0852DB4, _FIO_ReadFile)                         // Storage::Storage.c Read
THUMB_FN(0xE08531A2,  FIO_SeekSkipFile)                     // Storage::Storage.c Search
THUMB_FN(0xE0853268, _FIO_WriteFile)                        // Storage::Storage.c Write
THUMB_FN(0xE085340C,  FIO_WriteFileIBus)                    // Storage::Storage.c "WriteIBus" (fd, u64 ibus, size); rejects CPU addresses
THUMB_FN(0xE0853094,  FIO_ReadFileIBus)                     // Storage::Storage.c "ReadIBus"  (fd, u64 ibus, size)
THUMB_FN(0xE0853DC2,  FIO_CloseFile)                        // Storage::Storage.c Close
THUMB_FN(0xE0854074, _FIO_GetFileSize64)                    // Storage::Storage.c AcqSize
THUMB_FN(0xE0854B7A, _FIO_RenameFile)                       // Storage::Storage.c Rename
THUMB_FN(0xE0855052, _FIO_CreateDirectory)                  // Storage::Storage.c CreateDir
THUMB_FN(0xE0855246,  FIO_Flush)                            // Storage::Storage.c Flush
THUMB_FN(0xE0855570, _FIO_FindFirstEx)                      // Storage::Storage.c FirstEnt
THUMB_FN(0xE0855682,  FIO_FindNextEx)                       // Storage::Storage.c NextEnt
THUMB_FN(0xE0855742,  FIO_FindClose)                        // Storage::Storage.c CloseEnt

/** Debug messages **/
THUMB_FN(0xE086AC2C,  DryosDebugMsg)                        // Easy to catch in init task: "InitializeIntercom", "CreateSequencer"

/** Eventprocs (call by name) **/
THUMB_FN(0xE0858BF8, call);

/** GUI timers **/
THUMB_FN(0xE0A26BDC,  SetHPTimerAfterNow)                   // System::HPTimer.c
THUMB_FN(0xE0A26C6E,  SetHPTimerNextTick)                   // System::HPTimer.c; next function; same "worker" as SetHPTimerAfterNow()
THUMB_FN(0xE08518D0,  SetTimerAfter)                        // SystemIF::Timer1m.c
THUMB_FN(0xE085198A,  CancelTimer)                          // CancelRefreshTimer, CancelPlayTimer

/** Interrupts **/
THUMB_FN(0xE016F57C,  send_software_interrupt)              // int 10 is used by DryOS to sleep/wake cpu1

/* RPC: RAM code (module at 0xdffc5000). */
THUMB_FN(0xdffc750e, _request_RPC)                          // (func, arg) -> 0 ok / -1 timeout; wraps irq-off
THUMB_FN(0xdffc752e, clear_RPC_request)                     // () -> 0; wraps irq-off

// MMU related, required by CONFIG_MMU features
THUMB_FN(0xE084C992, change_mmu_tables)                     // Updates TTBRs and does TLB maintenance

// slightly MMU related, used by CONFIG_MMU_REMAP
THUMB_FN(0xE086C188, memcpy_dryos)                          // Thumb bx pc veneer -> unaligned-safe ARM memcpy (0xE086C18C)

/** Memory allocation **/
THUMB_FN(0xE0869D28, _AllocateMemory)                       // NG AllocateMemory
THUMB_FN(0xE0869EEE, _FreeMemory)                           // uses the same heap
THUMB_FN(0xE0869BB2,  GetMemoryInformation)                 // called from _AllocateMemory()
THUMB_FN(0xE0869B86,  GetSizeOfMaxRegion)                   // called from _AllocateMemory()
THUMB_FN(0xE086BCA0, _alloc_dma_memory)                     // allocates 64 bytes more, aligns at 32 and sets the uncacheable bit
THUMB_FN(0xE086BCA6, _free_dma_memory)                      // paired with the above; clears the uncacheable bit and frees the raw pointer
THUMB_FN(0xE05B9914, _malloc)                               // Just before conditional uart_printf("can't malloc")
THUMB_FN(0xE05B994C, _free)                                 // After malloc() in ROM

/** Memory info **/
THUMB_FN(0xE01232CE,  res_memshow)                          // DIGIC X replacement of smemShowFix()
THUMB_FN(0xE0358984,  memmap_info)                          // Exception vector, DRYOS system memory etc
THUMB_FN(0xE0365A50,  malloc_info)                          // Malloc Information
THUMB_FN(0xE0365AE8,  sysmem_info)                          // System Memory Information

/** Misc **/
THUMB_FN(0xE086C890,  uart_printf)                          // in init task, prints "%s READY\n"
THUMB_FN(0xE0120526,  vsnprintf)                            // called by LogFile_printf (0xE012107A -> bl 0xE0120526)

THUMB_FN(0xE0A81C14,  dump_to_file)

/** Tasks **/
DATA_PTR(    0x44c4,  task_dispatch_hook)
THUMB_FN(0xE011A4AC,  task_trampoline)
THUMB_FN(0xE0500988, _get_task_info_by_id)                  // via extask

/** Recursive locks **/
THUMB_FN(0xE086BBD8,  CreateRecursiveLock)                  // SystemIF::KerMisc.c (1.5.0: matched via debug string @0xE086BC14)
THUMB_FN(0xE083F0D0,  AcquireRecursiveLock)                 // SystemIF::KerRLock.c
THUMB_FN(0xE083F1BA,  ReleaseRecursiveLock)                 // SystemIF::KerRLock.c

/** Semaphores **/
THUMB_FN(0xE086C63C,  create_named_semaphore)               // SystemIF::KerSem.c
THUMB_FN(0xE086C7EA,  give_semaphore)                       // SystemIF::KerSem.c
THUMB_FN(0xE086C760,  take_semaphore)                       // SystemIF::KerSem.c
THUMB_FN(0xE086C728,  take_semaphore_now)

/** GUI **/
DATA_PTR(    0x4ED8,  gui_main_struct)                      // via string "QueueClearFlg Clear"
DATA_PTR(   0x18994,  gui_task_list)                        // via WINSYS_CreateController()
THUMB_FN(0xE04700FA,  gui_main_task)                        // via task_create("GuiMainTask"...
THUMB_FN(0xE0470098,  gui_enqueue_message)
THUMB_FN(0xE0470034,  putBackMessageEvent)
THUMB_FN(0xE06016DA,  gui_massive_event_loop)               // various "GUICMD_"* strings
THUMB_FN(0xE08286F2,  SetGUIRequestMode)                    // by debug message. New style (RP+)
// gui_init_end and GUI_Control DNE. Implemented via function_overrides.

/** Dialog API **/
THUMB_FN(0xE082D110,  dialog_redraw)                        // via WindowSystem::Dialog.c line 0x29b
THUMB_FN(0xE0820764,  dialog_set_property_str)              // call with "RF-TEST" as 3rd arg

/** GUI timers **/
THUMB_FN(0xE0B23ACA,  StartDateTimer)                       // by debug message
THUMB_FN(0xE0B23B5A,  CancelDateTimer)                      // by debug message

/** Queue **/
THUMB_FN(0xE08403A0,  msg_queue_create)                     // SystemIF::KerQueue.c
THUMB_FN(0xE0840480,  msg_queue_receive)                    // SystemIF::KerQueue.c
THUMB_FN(0xE084060E,  msg_queue_post)                       // SystemIF::KerQueue.c
THUMB_FN(0xE084064C,  msg_queue_count)                      // via string "warning! QueueLength"

/** Memory **/
THUMB_FN(0xE0A43410,  AllocateMemoryResource)               // System::RscWrap.c slot 0
THUMB_FN(0xE0A43442,  AllocateContinuousMemoryResource)     // System::RscWrap.c slot 1
THUMB_FN(0xE0A43474,  FreeMemoryResource)                   // System::RscWrap.c slot 2
THUMB_FN(0xE084A9CC,  GetFirstChunkFromSuite)
THUMB_FN(0xE084B2B2,  GetNextMemoryChunk)
THUMB_FN(0xE084A742, _GetMemoryAddressOfMemoryChunk)
THUMB_FN(0xE084A792,  GetIBusAddressOfMemoryChunk)
THUMB_FN(0xE084A39C,  CreateMemoryChunk)
THUMB_FN(0xE084A93C,  AddMemoryChunk)
THUMB_FN(0xE084AE74,  CreateMemorySuite)
THUMB_FN(0xE084AB98,  DeleteMemorySuite)
THUMB_FN(0xE084CA52,  WorkMem_Alloc)                        // (area id, cbr(ctx, handle), ctx), async; table 0xE0F3E418
THUMB_FN(0xE084CAB0,  WorkMem_Free)                         // (handle, cbr(ctx), ctx), async

/** Uncategorized **/
DATA_PTR(       0x0,  sd_device)
THUMB_FN(0xE0BAF408,  _LoadCalendarFromRTC)                 // Used in SetStartMovieRecDate();
THUMB_FN(0xE03FF610,  ErrForCamera_handler)                 // via debug msg: "DlgErrForCamera.c TERMINATE_WINSYS"

/** Per-frame results (ImgResultBook) **/
THUMB_FN(0xE0851BF6, img_result_can_read)                   // (kind) -> 1 once something was published
THUMB_FN(0xE07DB0F8, img_result_ae_frame)                   // (0 = latest) -> AE frame result, kind 0x11; used by lvae_GetExposure
THUMB_FN(0xE07DAC2A, img_result_wb_gain)                    // (0 = latest) -> u32 R, G1, G2, B, kind 0x16; RESULTBOOK_COLOR_WBGAIN

/** Properties **/
THUMB_FN(0xE085B854, _prop_cleanup)
THUMB_FN(0xE085B25C,  prop_register_slave)
THUMB_FN(0xE085B332, _prop_request_change)

/** General FEATURE_VRAM_RGBA stubs **/
DATA_PTR(   0x18b00, winsys_sem);
DATA_PTR(   0x18ac8, _rgb_vram_info);
THUMB_FN(0xE01AC2E0, XimrExe);

/** Things needed for CONFIG_COMPOSITOR_XCM **/
THUMB_FN(0xE01877DC, XCM_GetSourceSurface)                  // by debug message
DATA_PTR(  0x145a50, _pXCM);

/** For CONFIG_COMPOSITOR_DEDICATED_LAYER: XCM_V2 API **/
THUMB_FN(0xE018757A, XCM_SetSourceSurface)                  // "XCM_SetSourceSurface layerIndex = %d"
THUMB_FN(0xE0187814, XCM_SetSourceArea)                     // "XCM_SetSourceArea layerIndex = %d"
THUMB_FN(0xE0187866, XCM_SetLayerOffset)                    // "XCM_SetLayerOffset layerIndex = %d"
THUMB_FN(0xE0259F3C, XOC_SetLayerEnable)                    // VMIX wrapper -> XOC_SetLayerEnable 0xE01A81A6
DATA_PTR(   0x18b14, display_refresh_needed)

/** Wrong on purpose **/
DATA_PTR(       0x0,  LCD_Palette)

/** App handlers **/
THUMB_FN(0xE0808636,  PlayMain_handler)                     // via debug string "PlayMain_StartPlayMain"
THUMB_FN(0xE09E13C6,  ShootOlcApp_handler)                  // via debug string "StartShootOlcApp PushPalette(%d)"
THUMB_FN(0xE064A55C,  LiveViewApp_handler)                  // via debug string "StartLiveViewApp"
THUMB_FN(0xe9999999,  PlayMovieGuideApp_handler)            // PlayMovieGuideApp DNE on R8

DATA_PTR(   0x1e8c0,  LiveViewApp_dialog)                   // verified in StartLiveViewAFFrameButtonApp (0xE065E89A): [0x1e8e4 + 4]

/**
 * EDMAC mem2mem (CONFIG_EDMAC_MEMCPY_DX, src/edmac-memcpy-dx.c)
 * Engine::MemoryToMemoryEsub1.c.
 */
THUMB_FN(0xE0DD2354, MemToMemE1_SetupEDMAC)
THUMB_FN(0xE0DD2472, MemToMemE1_Term)
THUMB_FN(0xE0DD2492, MemToMemE1_RegisterCBR)
THUMB_FN(0xE0DD249C, MemToMemE1_ResetCBR)
THUMB_FN(0xE0DD24A8, MemToMemE1_Start)
THUMB_FN(0xE0DD24C2, MemToMemE1_Stop)
THUMB_FN(0xE0DD258C, MemToMemE1_SetAddress)
THUMB_FN(0xE0DD25BC, MemToMemE1_SetSize)

/** Engine::PwrMng.c **/
THUMB_FN(0xE0B02C46, PwrMng_WakeSubChips)
THUMB_FN(0xE0B02C78, PwrMng_SuspendSubChips)

/** ERMGR resource locks **/
THUMB_FN(0xE085997E, ErscCreateLockEntry)
THUMB_FN(0xE0859B6A, ErscLockResources)
THUMB_FN(0xE0859C36, ErscUnLockResources)
