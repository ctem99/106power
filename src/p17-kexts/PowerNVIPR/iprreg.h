/*
 * What IBM's SAS RAID adapters of the SIS-64 kind and a driver say to each other: registers, the request block, the answers. The numbers
 * are those that Linux's driver uses, drivers/scsi/ipr.h (H below) and ipr.c (C) of commit ca20d5a011d35fc25e328fe31ac47f7aae557c5a,
 * each with its line. Everything in memory is big-endian; the registers are little-endian once ENDIAN_SWAP has its key.
 */
#ifndef IPRREG_H
#define IPRREG_H

/* registers in BAR 0 (C 141-168, "CRoC"). The interrupt registers have 64 bits, whose upper half is at the lower address */
enum {
    SENSE_HIGH = 0x00, SENSE_LOW = 0x04,        /* what there is to interrupt for */
    CLEAR_HIGH = 0x08, CLEAR_LOW = 0x0c,
    MASK = 0x10, MASK_HIGH = 0x10, MASK_LOW = 0x14,     /* written: masks these; read: those masked */
    UNMASK = 0x18, UNMASK_LOW = 0x1c,
    ALERT_LOW = 0x24,                           /* from the host to the adapter: written sets, read shows */
    MAILBOX = 0x44,
    STAGE = 0x5c,                               /* how far the adapter's start is */
    DUMP_ADDRESS = 0x64, DUMP_DATA = 0x68,
    REQUEST = 0x70,                             /* 64 bits: takes the address of a request block (ioarrin_reg) */
    ENDIAN_SWAP = 0x84
};
#define ENDIAN_SWAP_KEY         0x00080800      /* H 1308 */

/* the upper half (H 273-275, C 8126) */
#define HIGH_STAGE_CHANGE       0x80000000
#define HIGH_CRITICAL_OPERATION 0x02000000
/* the lower half (H 278-295) */
#define LOW_OPERATIONAL         0x80000000      /* "transition to operational" */
#define LOW_TRANSFER_FAILED     0x10000000      /* of a request block */
#define LOW_UNIT_CHECK          0x08000000
#define LOW_NO_QUEUE            0x04000000
#define LOW_DEBUG               0x01000000      /* written to SENSE_LOW it makes an interrupt (C 9336-9348) */
#define LOW_REQUEST_LOST        0x00000010
#define LOW_REGISTER_ERROR      0x00000008
#define LOW_ANSWERS             0x00000002      /* the answer queue has grown */
#define LOW_ERRORS              (LOW_TRANSFER_FAILED | LOW_UNIT_CHECK | LOW_NO_QUEUE | LOW_REQUEST_LOST | LOW_REGISTER_ERROR)

/* to ALERT_LOW (H 264, 265, 297, 299) */
#define ALERT_START             0x82800000
#define ALERT_START_AGAIN       0x40000000      /* with it, from the second start on (C 6492) */
#define ALERT_RESET             0x01000000
#define ALERT_SELF_TEST         0x00000100

/* STAGE (H 267-272, C 7579-7591) */
#define STAGE_NAME              0xff000000
#define STAGE_SECONDS           0x0000ffff
#define STAGE_UNKNOWN           0x00000000
#define STAGE_LAST              0xb0000000      /* the next is "operational" */

/* the time each step may take, in seconds unless named otherwise (H 216-233, 267-268, C 8274) */
enum {
    STAGE_LEAST = 5, STAGE_USUAL = 30, STAGE_MOST = 12 * 60, STAGE_UNNAMED = 5 * 60,
    ORDER_TIME = 30, SUPPORT_TIME = 2 * 60, VOLUME_TIME = 2 * 60, SHUTDOWN_TIME = 10 * 60, SHORT_SHUTDOWN_TIME = 2 * 60,
    ALERT_MILLISECONDS = 100, CRITICAL_MILLISECONDS = 2000, SELF_TEST_MILLISECONDS = 2000, UNIT_CHECK_MILLISECONDS = 4000,
    RESETS = 3                                  /* after the first try (H 157) */
};

/* the request block (struct ipr_ioarcb, H 581-613, and in SIS-64 its part of H 573-578), at a multiple of 512 bytes */
enum {
    BLOCK_ADDRESS = 0x00,                       /* its own, 64 bits */
    BLOCK_HANDLE = 0x08,                        /* of whom it is for */
    BLOCK_ANSWER = 0x0c,                        /* what the answer queue gets */
    BLOCK_BYTES = 0x1c, BLOCK_READ_BYTES = 0x20,        /* of data; SIS-64 uses the first for both ways (C 5651) */
    BLOCK_LIST_BYTES = 0x28, BLOCK_READ_LIST_BYTES = 0x30,
    BLOCK_STATUS_LENGTH = 0x38,                 /* 16 bits */
    BLOCK_PACKET = 0x3c, PACKET_BYTES = 0x18,   /* struct ipr_cmd_pkt, H 514-543 */
    BLOCK_QUEUE = 0x3d, BLOCK_KIND = 0x3e, BLOCK_FLAGS_HIGH = 0x40, BLOCK_FLAGS_LOW = 0x41, BLOCK_COMMAND = 0x42,
    BLOCK_STATUS_ADDRESS = 0x58, BLOCK_LIST_ADDRESS = 0x60,
    BLOCK_BYTES_ALL = 0x80
};
#define ADAPTER_HANDLE          0xffffffff      /* H 183 */
#define ANSWER_SHIFT            2               /* H 487-490 */
#define ANSWER_TOGGLE           1
/* BLOCK_KIND (H 518-520) */
enum { KIND_SCSI = 0, KIND_ADAPTER = 1, KIND_MESSAGE = 2 };
/* the flags (H 526-537) */
#define HIGH_WRITE              0x80
#define HIGH_SYNC_COMPLETE      0x08            /* the queue goes on after an error */
#define HIGH_NO_LINK            0x04
#define LOW_ALIGNED             0x20
#define LOW_SIMPLE              0x02            /* a simple task: in any order beside others */
/* with the block's address in REQUEST (C 901-907) */
#define REQUEST_256             1               /* the adapter fetches 256 bytes */
#define REQUEST_512             4               /* or 512, for a list of more than 128 */

/* a piece of memory in a list (H 560-564, 551-555) */
enum { PIECE_FLAGS = 0, PIECE_BYTES = 4, PIECE_ADDRESS = 8, PIECE_ALL = 16 };
#define PIECE_READ              0x48000000
#define PIECE_WRITE             0x68000000
#define PIECE_LAST              0x01000000

/* the status (struct ipr_ioasa64, H 639-695) */
enum { STATUS_CODE = 0x00, STATUS_RESIDUAL = 0x08, STATUS_BLOCK = 0x28, STATUS_ALL = 0x98, STATUS_LENGTH = 0x90 /* C 8948 */ };

/* status codes (H 113-129), without their last byte */
#define CODE_SYNC_REQUIRED      0x023f0000
#define CODE_START_REQUIRED     0x02040200
#define CODE_RESET_REQUIRED     0x02048000
#define CODE_DEVICE_STATUS      0x04448500      /* a SCSI status of the device (C 6169-6171) */
#define CODE_INVALID_COMMAND    0x05200000      /* SCSI's sense 5/20/00 */
#define CODE_INVALID_FIELD      0x05240000      /* 5/24/00: a field of the command, or the request's kind (H 122) */
#define CODE_ENDED_BY_HOST      0x0b5a0000

/* commands of the adapter (H 190-211) */
enum {
    SET_ANSWER_QUEUE = 0xc4, QUERY_CONFIGURATION = 0xc5, TAKE_MESSAGE = 0xcf, SHUT_DOWN = 0xf7, SET_SUPPORTED = 0xfb
};
enum { MESSAGE_CHANGE = 1, MESSAGE_LOG = 2 };           /* H 202-203 */
enum { SHUT_DOWN_WHOLLY = 0x00, SHUT_DOWN_SHORT = 0x80 };       /* H 1361-1364 */
#define SUPPORT_ALL             0x80            /* H 205 */
/* SCSI commands (SPC-3, SBC-3) */
enum {
    TEST_UNIT_READY = 0x00, INQUIRY = 0x12, MODE_SENSE = 0x1a, START_STOP_UNIT = 0x1b, READ_10 = 0x28, WRITE_10 = 0x2a,
    SYNCHRONIZE_CACHE = 0x35, READ_16 = 0x88, WRITE_16 = 0x8a, SERVICE_ACTION_IN = 0x9e, READ_CAPACITY_16 = 0x10, CACHING_PAGE = 0x08
};

/* the configuration table (H 443-458) and an entry (struct ipr_config_table_entry64, H 413-434) */
enum { TABLE_ENTRIES = 0x00, TABLE_FLAGS = 0x04, TABLE_HEAD = 0x10, TABLE_ENTRIES_MOST = 1024 /* H 168 */ };
#define TABLE_FIRMWARE_WANTED   0x10
enum {
    ENTRY_TYPE = 0x00, ENTRY_HANDLE = 0x08, ENTRY_DEVICE = 0x10, ENTRY_LUN = 0x18, ENTRY_NAME = 0x20, ENTRY_PATH = 0x30,
    ENTRY_INQUIRY = 0x38, ENTRY_ALL = 0x80
};
enum { TYPE_ARRAY_DISK = 0x00, TYPE_SCSI = 0x01, TYPE_VOLUME = 0x02, TYPE_REMOTE_ARRAY_DISK = 0x03 };   /* H 384-390 */

/* a message (struct ipr_hcam, H 1124-1177) and what a log message holds (struct ipr_hostrcb64_error, H 1098-1118) */
enum {
    MESSAGE_WHAT = 0x01, MESSAGE_LOST = 0x02, MESSAGE_LAYOUT = 0x04, MESSAGE_LENGTH = 0x14, MESSAGE_BODY = 0x18, MESSAGE_ALL = 0xc30,
    LOG_CODE = MESSAGE_BODY, LOG_PATH = MESSAGE_BODY + 0x20, LOG_TEXT = MESSAGE_BODY + 0x40, LOG_TEXT_BYTES = 64
};
enum { WHAT_CHANGED = 0x00, WHAT_NEW = 0x01, WHAT_REMOVED = 0x02, WHAT_ERROR = 0x10 };          /* H 1130-1133 */

/* where a unit check leaves its message: a table in the adapter's memory, at MAILBOX (H 1188-1216, C 7749-7783) */
enum { DUMP_STATE = 0, DUMP_START = 4, DUMP_END = 5, DUMP_FLAGS = 7, DUMP_WORDS = 8 };          /* 32-bit words */
#define DUMP_READY              0xc4d4e3f3
#define DUMP_VALID              0x20000000      /* the flags are the first byte of their word */

#endif
