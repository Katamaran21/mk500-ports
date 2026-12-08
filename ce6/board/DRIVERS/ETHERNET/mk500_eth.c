/* CE6 NDIS 5 miniport for the MK500 SMSC LAN9211, nCS4 0x10000000.
 * Register layout: SMSC LAN911x/LAN921x data sheets. Board address and MAC/PHY
 * setup were checked against the supplied SMSC9211.dll. Polling handles RX,
 * TX and link changes without assuming the CE5 BSP's private SYSINTR 0x1a.
 */
#include <windows.h>
#include <ceddk.h>
#include <ndis.h>

#define REG_RX_DATA  0x00
#define REG_TX_DATA  0x20
#define REG_RX_STS   0x40
#define REG_TX_STS   0x48
#define REG_ID      0x50
#define REG_IRQ_CFG 0x54
#define REG_IRQ_STS 0x58
#define REG_IRQ_EN  0x5C
#define REG_BYTE    0x64
#define REG_RX_CFG  0x6C
#define REG_TX_CFG  0x70
#define REG_HW_CFG  0x74
#define REG_RX_DP   0x78
#define REG_RX_INFO 0x7C
#define REG_TX_INFO 0x80
#define REG_PMT     0x84
#define REG_RX_DROP 0xA0
#define REG_MAC_CMD 0xA4
#define REG_MAC_DATA 0xA8
#define REG_AFC     0xAC
#define CSR_MAC_CR  1
#define CSR_ADDR_H  2
#define CSR_ADDR_L  3
#define CSR_MII_ACC 6
#define CSR_MII_DATA 7
#define MAC_TXEN    0x00000008u
#define MAC_RXEN    0x00000004u
#define MAC_BCAST_DISABLE 0x00000800u
#define MAC_PROMISC 0x00040000u
#define MAC_ALLMULTI 0x00080000u
#define MAC_DUPLEX  0x00100000u
#define MAC_HBDIS   0x10000000u
#define FRAME_BYTES 1536
#define TX_DEPTH    16
#define FILTER_MASK (NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST | NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_BROADCAST | NDIS_PACKET_TYPE_PROMISCUOUS)

typedef struct {
    PNDIS_PACKET packet;
    DWORD bytes;
    BYTE data[FRAME_BYTES];
} TX_FRAME;

typedef struct {
    NDIS_HANDLE miniport, packetPool, bufferPool;
    PNDIS_PACKET receivePacket;
    PNDIS_BUFFER receiveBuffer;
    CRITICAL_SECTION lock;
    volatile DWORD *mmio;
    HANDLE event, thread;
    volatile BOOL stopping;
    BOOL connected, sleeping;
    DWORD chip, phy, filter, lookahead, macControl, linkSpeed;
    DWORD txOk, txError, rxOk, rxError, rxNoBuffer, nextTag;
    BYTE permanent[6], address[6];
    BYTE multicast[32][6];
    DWORD multicastCount;
    DWORD txFirst, txCount;
    TX_FRAME tx[TX_DEPTH];
    BYTE receiveData[FRAME_BYTES];
    BYTE transmitData[FRAME_BYTES];
} ADAPTER;

static NDIS_HANDLE wrapper;

static DWORD ReadReg(ADAPTER *a, DWORD offset) { return a->mmio[offset / 4]; }
static void WriteReg(ADAPTER *a, DWORD offset, DWORD value) { a->mmio[offset / 4] = value; }

static BOOL WaitClear(ADAPTER *a, DWORD offset, DWORD mask, DWORD ms)
{
    DWORD start = GetTickCount(), budget = 1000000;
    while (ReadReg(a, offset) & mask) {
        if (!--budget || (DWORD)(GetTickCount() - start) >= ms) return FALSE;
    }
    return TRUE;
}

static BOOL MacRead(ADAPTER *a, DWORD index, DWORD *value)
{
    if (!WaitClear(a, REG_MAC_CMD, 0x80000000, 20)) return FALSE;
    WriteReg(a, REG_MAC_CMD, 0xC0000000 | index);
    ReadReg(a, REG_BYTE);
    if (!WaitClear(a, REG_MAC_CMD, 0x80000000, 20)) return FALSE;
    *value = ReadReg(a, REG_MAC_DATA);
    return TRUE;
}

static BOOL MacWrite(ADAPTER *a, DWORD index, DWORD value)
{
    if (!WaitClear(a, REG_MAC_CMD, 0x80000000, 20)) return FALSE;
    WriteReg(a, REG_MAC_DATA, value);
    WriteReg(a, REG_MAC_CMD, 0x80000000 | index);
    ReadReg(a, REG_BYTE);
    return WaitClear(a, REG_MAC_CMD, 0x80000000, 20);
}

static BOOL PhyWait(ADAPTER *a)
{
    DWORD value, start = GetTickCount(), budget = 100000;
    do {
        if (!MacRead(a, CSR_MII_ACC, &value)) return FALSE;
        if (!(value & 1)) return TRUE;
    } while (--budget && (DWORD)(GetTickCount() - start) < 50);
    return FALSE;
}

static BOOL PhyRead(ADAPTER *a, DWORD reg, DWORD *value)
{
    return PhyWait(a) && MacWrite(a, CSR_MII_ACC, (a->phy << 11) | (reg << 6) | 1) &&
           PhyWait(a) && MacRead(a, CSR_MII_DATA, value);
}

static BOOL PhyWrite(ADAPTER *a, DWORD reg, DWORD value)
{
    return PhyWait(a) && MacWrite(a, CSR_MII_DATA, value) &&
           MacWrite(a, CSR_MII_ACC, (a->phy << 11) | (reg << 6) | 3) && PhyWait(a);
}

static BOOL ValidMac(const BYTE *mac)
{
    UINT i;
    BYTE any = 0, all = 0xFF;
    if (mac[0] & 1) return FALSE;
    for (i = 0; i < 6; ++i) { any |= mac[i]; all &= mac[i]; }
    return any && all != 0xFF;
}

static BOOL ApplyFilter(ADAPTER *a)
{
    DWORD control = a->macControl & ~(MAC_PROMISC | MAC_ALLMULTI | MAC_BCAST_DISABLE);
    if (a->filter & NDIS_PACKET_TYPE_PROMISCUOUS) control |= MAC_PROMISC;
    if (a->filter & (NDIS_PACKET_TYPE_MULTICAST | NDIS_PACKET_TYPE_ALL_MULTICAST)) control |= MAC_ALLMULTI;
    if (!(a->filter & NDIS_PACKET_TYPE_BROADCAST)) control |= MAC_BCAST_DISABLE;
    return MacWrite(a, CSR_MAC_CR, a->sleeping ? 0 : control);
}

static BOOL InitializeChip(ADAPTER *a)
{
    DWORD hi, lo, value;
    if (ReadReg(a, REG_BYTE) != 0x87654321) return FALSE;
    a->chip = ReadReg(a, REG_ID);
    if (!MacRead(a, CSR_ADDR_L, &lo) || !MacRead(a, CSR_ADDR_H, &hi)) return FALSE;
    if (!ValidMac(a->permanent)) {
        a->permanent[0] = (BYTE)lo; a->permanent[1] = (BYTE)(lo >> 8);
        a->permanent[2] = (BYTE)(lo >> 16); a->permanent[3] = (BYTE)(lo >> 24);
        a->permanent[4] = (BYTE)hi; a->permanent[5] = (BYTE)(hi >> 8);
    }
    if (!ValidMac(a->address)) memcpy(a->address, a->permanent, 6);
    /* Preserve the board's Ethernet address across the hardware reset. */
    if (!ValidMac(a->address)) {
        RETAILMSG(1, (L"MK500ETH: no valid factory MAC; configure NetworkAddress\r\n"));
        return FALSE;
    }
    WriteReg(a, REG_IRQ_EN, 0);
    WriteReg(a, REG_IRQ_CFG, ReadReg(a, REG_IRQ_CFG) & ~0x100u);
    WriteReg(a, REG_HW_CFG, ReadReg(a, REG_HW_CFG) | 1);
    if (!WaitClear(a, REG_HW_CFG, 1, 100) || (ReadReg(a, REG_HW_CFG) & 2)) return FALSE;
    WriteReg(a, REG_IRQ_EN, 0);
    WriteReg(a, REG_IRQ_STS, 0xFFFFFFFF);
    WriteReg(a, REG_HW_CFG, 0x00170000); /* 7 KiB TX FIFO, store and forward */
    WriteReg(a, REG_RX_CFG, 0); /* DWORD aligned, no receive data offset */
    WriteReg(a, REG_TX_CFG, 2);
    WriteReg(a, REG_AFC, 0x006E3740); /* thresholds for the remaining RX FIFO */
    lo = a->address[0] | ((DWORD)a->address[1] << 8) |
         ((DWORD)a->address[2] << 16) | ((DWORD)a->address[3] << 24);
    hi = a->address[4] | ((DWORD)a->address[5] << 8);
    if (!MacWrite(a, CSR_ADDR_L, lo) || !MacWrite(a, CSR_ADDR_H, hi)) return FALSE;
    a->phy = 1; /* Internal LAN9211 PHY */
    if (!PhyRead(a, 2, &value) || !value || value == 0xFFFF) return FALSE;
    if (!PhyWrite(a, 4, 0x01E1) || !PhyWrite(a, 0, 0x1200)) return FALSE;
    a->macControl = MAC_TXEN | MAC_RXEN | MAC_HBDIS;
    return ApplyFilter(a);
}

static BOOL UpdateLink(ADAPTER *a)
{
    DWORD status, advertise, partner, common;
    BOOL connected;
    if (!PhyRead(a, 1, &status) || !PhyRead(a, 1, &status)) return FALSE;
    connected = !a->sleeping && status != 0xFFFF && (status & 4);
    if (connected && PhyRead(a, 4, &advertise) && PhyRead(a, 5, &partner)) {
        common = advertise & partner;
        a->linkSpeed = (common & 0x0180) ? 1000000 : 100000;
        if ((common & 0x0100) || (!(common & 0x0080) && (common & 0x0040))) a->macControl |= MAC_DUPLEX;
        else a->macControl &= ~MAC_DUPLEX;
        ApplyFilter(a);
    }
    if (connected == a->connected) return FALSE;
    a->connected = connected;
    RETAILMSG(1, (L"MK500ETH: Ethernet link %s speed=%u Mbps\r\n",
                  connected ? L"up" : L"down", a->linkSpeed / 10000));
    return TRUE;
}

static BOOL Transmit(ADAPTER *a, const BYTE *data, DWORD bytes)
{
    DWORD word, offset, count;
    if ((ReadReg(a, REG_TX_INFO) & 0xFFFF) < ((bytes + 3) & ~3u) + 8) return FALSE;
    WriteReg(a, REG_TX_DATA, 0x3000 | bytes); /* first and last segment */
    WriteReg(a, REG_TX_DATA, (++a->nextTag << 16) | bytes);
    for (offset = 0; offset < bytes; offset += 4) {
        word = 0;
        count = bytes - offset;
        memcpy(&word, data + offset, count < 4 ? count : 4);
        WriteReg(a, REG_TX_DATA, word);
    }
    return TRUE;
}

static DWORD Receive(ADAPTER *a)
{
    DWORD status, length, words, i, word;
    if (!(ReadReg(a, REG_RX_INFO) & 0x00FF0000)) return 0;
    status = ReadReg(a, REG_RX_STS);
    length = (status >> 16) & 0x3FFF;
    if (length > FRAME_BYTES) {
        WriteReg(a, REG_RX_DP, 0x80000000);
        WaitClear(a, REG_RX_DP, 0x80000000, 20);
        ++a->rxError;
        return 0;
    }
    words = (length + 3) / 4;
    for (i = 0; i < words; ++i) {
        word = ReadReg(a, REG_RX_DATA);
        memcpy(a->receiveData + i * 4, &word, 4);
    }
    if ((status & 0x8000) || length < 18 || length > 1518) {
        ++a->rxError;
        return 0;
    }
    return length - 4; /* The FCS is included in the hardware status length. */
}

static BOOL AcceptFrame(ADAPTER *a)
{
    UINT i;
    const BYTE *destination = a->receiveData;
    static const BYTE broadcast[6] = {255,255,255,255,255,255};
    if (a->filter & NDIS_PACKET_TYPE_PROMISCUOUS) return TRUE;
    if (!memcmp(destination, broadcast, 6)) return (a->filter & NDIS_PACKET_TYPE_BROADCAST) != 0;
    if (destination[0] & 1) {
        if (a->filter & NDIS_PACKET_TYPE_ALL_MULTICAST) return TRUE;
        if (a->filter & NDIS_PACKET_TYPE_MULTICAST)
            for (i = 0; i < a->multicastCount; ++i)
                if (!memcmp(destination, a->multicast[i], 6)) return TRUE;
        return FALSE;
    }
    return (a->filter & NDIS_PACKET_TYPE_DIRECTED) && !memcmp(destination, a->address, 6);
}

static DWORD PollThread(void *context)
{
    ADAPTER *a = (ADAPTER *)context;
    PNDIS_PACKET completed[TX_DEPTH];
    NDIS_STATUS completions[TX_DEPTH];
    DWORD linkTick = GetTickCount() - 1000, length, status, i, done, burst;
    BOOL changed, accepted, connected;
    CeSetThreadPriority(GetCurrentThread(), 150);
    while (!a->stopping) {
        WaitForSingleObject(a->event, 10);
        if (a->stopping) break;
        EnterCriticalSection(&a->lock);
        changed = FALSE;
        if ((DWORD)(GetTickCount() - linkTick) >= 500) {
            linkTick = GetTickCount();
            changed = UpdateLink(a);
        }
        connected = a->connected;
        for (burst = 0; burst < 32 && (ReadReg(a, REG_TX_INFO) & 0x00FF0000); ++burst) {
            status = ReadReg(a, REG_TX_STS);
            if (status & 0x8000) ++a->txError;
            else ++a->txOk;
        }
        done = 0;
        while (a->txCount && done < TX_DEPTH) {
            TX_FRAME *frame = &a->tx[a->txFirst];
            if (connected && !a->sleeping && !Transmit(a, frame->data, frame->bytes)) break;
            completed[done] = frame->packet;
            completions[done++] = connected && !a->sleeping ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
            frame->packet = NULL;
            a->txFirst = (a->txFirst + 1) % TX_DEPTH;
            --a->txCount;
        }
        LeaveCriticalSection(&a->lock);
        for (i = 0; i < done; ++i) NdisMSendComplete(a->miniport, completed[i], completions[i]);
        if (changed) {
            NdisMIndicateStatus(a->miniport, connected ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT, NULL, 0);
            NdisMIndicateStatusComplete(a->miniport);
        }
        for (burst = 0; burst < 16 && !a->stopping; ++burst) {
            EnterCriticalSection(&a->lock);
            length = a->sleeping ? 0 : Receive(a);
            accepted = length && AcceptFrame(a);
            if (accepted) ++a->rxOk;
            LeaveCriticalSection(&a->lock);
            if (!length) break;
            if (!accepted) continue;
            NdisAdjustBufferLength(a->receiveBuffer, length);
            NdisRecalculatePacketCounts(a->receivePacket);
            NDIS_SET_PACKET_HEADER_SIZE(a->receivePacket, 14);
            /* RESOURCES keeps ownership with us; NDIS copies synchronously. */
            NDIS_SET_PACKET_STATUS(a->receivePacket, NDIS_STATUS_RESOURCES);
            NdisMIndicateReceivePacket(a->miniport, &a->receivePacket, 1);
        }
    }
    return 0;
}

static VOID Halt(NDIS_HANDLE context)
{
    ADAPTER *a = (ADAPTER *)context;
    DWORD i;
    a->stopping = TRUE;
    if (a->event) SetEvent(a->event);
    if (a->thread) {
        WaitForSingleObject(a->thread, INFINITE);
        CloseHandle(a->thread);
    }
    for (i = 0; i < TX_DEPTH; ++i)
        if (a->tx[i].packet) NdisMSendComplete(a->miniport, a->tx[i].packet, NDIS_STATUS_FAILURE);
    if (a->mmio) {
        if (ReadReg(a, REG_BYTE) == 0x87654321) {
            WriteReg(a, REG_IRQ_EN, 0);
            MacWrite(a, CSR_MAC_CR, 0);
            WriteReg(a, REG_TX_CFG, 0);
        }
        MmUnmapIoSpace((void *)a->mmio, 0x1000);
    }
    if (a->receiveBuffer) NdisFreeBuffer(a->receiveBuffer);
    if (a->receivePacket) NdisFreePacket(a->receivePacket);
    if (a->bufferPool) NdisFreeBufferPool(a->bufferPool);
    if (a->packetPool) NdisFreePacketPool(a->packetPool);
    if (a->event) CloseHandle(a->event);
    DeleteCriticalSection(&a->lock);
    LocalFree(a);
}

static NDIS_STATUS Initialize(PNDIS_STATUS openError, PUINT selected,
    PNDIS_MEDIUM media, UINT mediaCount, NDIS_HANDLE miniport, NDIS_HANDLE configuration)
{
    ADAPTER *a;
    NDIS_HANDLE key;
    NDIS_STATUS status;
    PHYSICAL_ADDRESS pa;
    PNDIS_CONFIGURATION_PARAMETER parameter;
    NDIS_STRING name = {sizeof(L"IoBaseAddress") - sizeof(WCHAR), sizeof(L"IoBaseAddress"), L"IoBaseAddress"};
    void *networkAddress;
    UINT networkAddressBytes, i;
    DWORD base = 0x10000000;
    for (i = 0; i < mediaCount; ++i) if (media[i] == NdisMedium802_3) break;
    if (i == mediaCount) return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *selected = i;
    *openError = NDIS_STATUS_SUCCESS;
    a = (ADAPTER *)LocalAlloc(LPTR, sizeof(*a));
    if (!a) return NDIS_STATUS_RESOURCES;
    InitializeCriticalSection(&a->lock);
    a->miniport = miniport;
    a->linkSpeed = 1000000;
    a->lookahead = 1500;
    NdisOpenConfiguration(&status, &key, configuration);
    if (status == NDIS_STATUS_SUCCESS) {
        NdisReadConfiguration(&status, &parameter, key, &name, NdisParameterInteger);
        if (status == NDIS_STATUS_SUCCESS) base = parameter->ParameterData.IntegerData;
        NdisReadNetworkAddress(&status, &networkAddress, &networkAddressBytes, key);
        if (status == NDIS_STATUS_SUCCESS && networkAddressBytes == 6 && ValidMac((BYTE *)networkAddress))
            memcpy(a->address, networkAddress, 6);
        NdisCloseConfiguration(key);
    }
    /* Only the supplied MK500 board bank is supported. */
    if (base != 0x10000000) { Halt(a); return NDIS_STATUS_ADAPTER_NOT_FOUND; }
    pa.QuadPart = base;
    a->mmio = (volatile DWORD *)MmMapIoSpace(pa, 0x1000, FALSE);
    if (!a->mmio || !InitializeChip(a)) {
        RETAILMSG(1, (L"MK500ETH: LAN9211 unavailable at 10000000 (expected in CERF)\r\n"));
        Halt(a);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    if (!ValidMac(a->permanent)) memcpy(a->permanent, a->address, 6);
    NdisMSetAttributesEx(miniport, a, 0, NDIS_ATTRIBUTE_DESERIALIZE | NDIS_ATTRIBUTE_IGNORE_PACKET_TIMEOUT, NdisInterfaceInternal);
    NdisAllocatePacketPool(&status, &a->packetPool, 1, 0);
    if (status != NDIS_STATUS_SUCCESS) goto failure;
    NdisAllocateBufferPool(&status, &a->bufferPool, 1);
    if (status != NDIS_STATUS_SUCCESS) goto failure;
    NdisAllocatePacket(&status, &a->receivePacket, a->packetPool);
    if (status != NDIS_STATUS_SUCCESS) goto failure;
    NdisAllocateBuffer(&status, &a->receiveBuffer, a->bufferPool, a->receiveData, FRAME_BYTES);
    if (status != NDIS_STATUS_SUCCESS) goto failure;
    NdisChainBufferAtFront(a->receivePacket, a->receiveBuffer);
    a->event = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!a->event) goto failure;
    a->thread = CreateThread(NULL, 0, PollThread, a, 0, NULL);
    if (!a->thread) goto failure;
    RETAILMSG(1, (L"MK500ETH: chip=%08X MAC=%02X:%02X:%02X:%02X:%02X:%02X, NDIS5 RX/TX enabled\r\n",
                  a->chip, a->address[0], a->address[1], a->address[2], a->address[3], a->address[4], a->address[5]));
    return NDIS_STATUS_SUCCESS;
failure:
    Halt(a);
    return NDIS_STATUS_RESOURCES;
}

static NDIS_STATUS Send(NDIS_HANDLE context, PNDIS_PACKET packet, UINT flags)
{
    ADAPTER *a = (ADAPTER *)context;
    PNDIS_BUFFER buffer;
    void *address;
    UINT bytes, length, copied = 0;
    DWORD slot;
    NDIS_STATUS result = NDIS_STATUS_SUCCESS;
    NdisQueryPacket(packet, NULL, NULL, &buffer, &length);
    if (length < 14 || length > 1514) return NDIS_STATUS_INVALID_PACKET;
    EnterCriticalSection(&a->lock);
    if (a->stopping || a->sleeping || !a->connected) { result = NDIS_STATUS_FAILURE; goto done; }
    while (buffer) {
        NdisQueryBuffer(buffer, &address, &bytes);
        if (bytes > length - copied) { result = NDIS_STATUS_INVALID_PACKET; goto done; }
        memcpy(a->transmitData + copied, address, bytes);
        copied += bytes;
        NdisGetNextBuffer(buffer, &buffer);
    }
    if (copied != length) { result = NDIS_STATUS_INVALID_PACKET; goto done; }
    if (!a->txCount && Transmit(a, a->transmitData, length)) goto done;
    if (a->txCount == TX_DEPTH) { result = NDIS_STATUS_FAILURE; ++a->txError; goto done; }
    slot = (a->txFirst + a->txCount) % TX_DEPTH;
    memcpy(a->tx[slot].data, a->transmitData, length);
    a->tx[slot].bytes = length;
    a->tx[slot].packet = packet;
    ++a->txCount;
    result = NDIS_STATUS_PENDING;
    SetEvent(a->event);
done:
    LeaveCriticalSection(&a->lock);
    return result;
}

static NDIS_STATUS Reset(PBOOLEAN addressingReset, NDIS_HANDLE context)
{
    ADAPTER *a = (ADAPTER *)context;
    PNDIS_PACKET failed[TX_DEPTH];
    DWORD i, count;
    BOOL ready;
    EnterCriticalSection(&a->lock);
    count = a->txCount;
    for (i = 0; i < count; ++i) {
        DWORD slot = (a->txFirst + i) % TX_DEPTH;
        failed[i] = a->tx[slot].packet;
        a->tx[slot].packet = NULL;
    }
    a->txFirst = a->txCount = 0;
    ready = InitializeChip(a);
    *addressingReset = TRUE;
    LeaveCriticalSection(&a->lock);
    for (i = 0; i < count; ++i) NdisMSendComplete(a->miniport, failed[i], NDIS_STATUS_FAILURE);
    return ready ? NDIS_STATUS_SUCCESS : NDIS_STATUS_HARD_ERRORS;
}

static const NDIS_OID supported[] = {
    OID_GEN_SUPPORTED_LIST, OID_GEN_HARDWARE_STATUS, OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE, OID_GEN_MAXIMUM_LOOKAHEAD, OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_LINK_SPEED, OID_GEN_TRANSMIT_BUFFER_SPACE, OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE, OID_GEN_RECEIVE_BLOCK_SIZE, OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION, OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_DRIVER_VERSION, OID_GEN_MAXIMUM_TOTAL_SIZE, OID_GEN_MAC_OPTIONS,
    OID_GEN_MEDIA_CONNECT_STATUS, OID_GEN_MAXIMUM_SEND_PACKETS, OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_XMIT_OK, OID_GEN_RCV_OK, OID_GEN_XMIT_ERROR, OID_GEN_RCV_ERROR, OID_GEN_RCV_NO_BUFFER,
    OID_802_3_PERMANENT_ADDRESS, OID_802_3_CURRENT_ADDRESS, OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE, OID_802_3_RCV_ERROR_ALIGNMENT,
    OID_802_3_XMIT_ONE_COLLISION, OID_802_3_XMIT_MORE_COLLISIONS,
    OID_PNP_CAPABILITIES, OID_PNP_QUERY_POWER, OID_PNP_SET_POWER
};

static NDIS_STATUS Query(NDIS_HANDLE context, NDIS_OID oid, void *output,
    ULONG capacity, PULONG written, PULONG needed)
{
    ADAPTER *a = (ADAPTER *)context;
    ULONG value = 0, bytes = sizeof(value);
    USHORT version = 0x0500;
    const void *source = &value;
    static const char vendor[] = "MK500 SMSC LAN9211 Ethernet";
    NDIS_PNP_CAPABILITIES power = {0};
    NDIS_STATUS result = NDIS_STATUS_SUCCESS;
    *written = *needed = 0;
    EnterCriticalSection(&a->lock);
    switch (oid) {
    case OID_GEN_SUPPORTED_LIST: source = supported; bytes = sizeof(supported); break;
    case OID_GEN_HARDWARE_STATUS: value = NdisHardwareStatusReady; break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE: value = NdisMedium802_3; break;
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE: value = 1500; break;
    case OID_GEN_MAXIMUM_TOTAL_SIZE: value = 1514; break;
    case OID_GEN_LINK_SPEED: value = a->linkSpeed; break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE: value = TX_DEPTH * FRAME_BYTES; break;
    case OID_GEN_RECEIVE_BUFFER_SPACE: value = 9 * 1024; break;
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE: value = FRAME_BYTES; break;
    case OID_GEN_VENDOR_ID: value = ((DWORD)a->permanent[0] << 24) | ((DWORD)a->permanent[1] << 16) | ((DWORD)a->permanent[2] << 8); break;
    case OID_GEN_VENDOR_DESCRIPTION: source = vendor; bytes = sizeof(vendor); break;
    case OID_GEN_CURRENT_PACKET_FILTER: value = a->filter; break;
    case OID_GEN_CURRENT_LOOKAHEAD: value = a->lookahead; break;
    case OID_GEN_DRIVER_VERSION: source = &version; bytes = sizeof(version); break;
    case OID_GEN_VENDOR_DRIVER_VERSION: value = 0x00010000; break;
    case OID_GEN_MEDIA_CONNECT_STATUS: value = a->connected ? NdisMediaStateConnected : NdisMediaStateDisconnected; break;
    case OID_GEN_MAC_OPTIONS: value = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | NDIS_MAC_OPTION_NO_LOOPBACK; break;
    case OID_GEN_MAXIMUM_SEND_PACKETS: value = TX_DEPTH; break;
    case OID_GEN_XMIT_OK: value = a->txOk; break;
    case OID_GEN_RCV_OK: value = a->rxOk; break;
    case OID_GEN_XMIT_ERROR: value = a->txError; break;
    case OID_GEN_RCV_ERROR:
    case OID_802_3_RCV_ERROR_ALIGNMENT: value = a->rxError; break;
    case OID_GEN_RCV_NO_BUFFER: value = a->rxNoBuffer; break;
    case OID_802_3_PERMANENT_ADDRESS: source = a->permanent; bytes = 6; break;
    case OID_802_3_CURRENT_ADDRESS: source = a->address; bytes = 6; break;
    case OID_802_3_MULTICAST_LIST: source = a->multicast; bytes = a->multicastCount * 6; break;
    case OID_802_3_MAXIMUM_LIST_SIZE: value = 32; break;
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS: value = 0; break;
    case OID_PNP_CAPABILITIES: source = &power; bytes = sizeof(power); break;
    default: result = NDIS_STATUS_NOT_SUPPORTED; break;
    }
    if (result == NDIS_STATUS_SUCCESS) {
        if (capacity < bytes) { *needed = bytes; result = NDIS_STATUS_INVALID_LENGTH; }
        else { memcpy(output, source, bytes); *written = bytes; }
    }
    LeaveCriticalSection(&a->lock);
    return result;
}

static NDIS_STATUS Set(NDIS_HANDLE context, NDIS_OID oid, void *input,
    ULONG bytes, PULONG read, PULONG needed)
{
    ADAPTER *a = (ADAPTER *)context;
    DWORD value, oldFilter;
    NDIS_STATUS result = NDIS_STATUS_SUCCESS;
    *read = *needed = 0;
    if (oid != OID_802_3_MULTICAST_LIST && bytes != sizeof(DWORD)) {
        *needed = sizeof(DWORD);
        return NDIS_STATUS_INVALID_LENGTH;
    }
    EnterCriticalSection(&a->lock);
    if (oid == OID_802_3_MULTICAST_LIST) {
        if (bytes % 6 || bytes > sizeof(a->multicast)) result = NDIS_STATUS_INVALID_LENGTH;
        else { memcpy(a->multicast, input, bytes); a->multicastCount = bytes / 6; }
    } else {
        memcpy(&value, input, sizeof(value));
        switch (oid) {
        case OID_GEN_CURRENT_PACKET_FILTER:
            if (value & ~FILTER_MASK) { result = NDIS_STATUS_NOT_SUPPORTED; break; }
            oldFilter = a->filter;
            a->filter = value;
            if (!ApplyFilter(a)) { a->filter = oldFilter; result = NDIS_STATUS_HARD_ERRORS; }
            break;
        case OID_GEN_CURRENT_LOOKAHEAD:
            if (value > 1500) result = NDIS_STATUS_INVALID_DATA;
            else a->lookahead = value;
            break;
        case OID_PNP_QUERY_POWER:
        case OID_PNP_SET_POWER:
            if (value < NdisDeviceStateD0 || value > NdisDeviceStateD3) { result = NDIS_STATUS_INVALID_DATA; break; }
            if (oid == OID_PNP_SET_POWER) {
                a->sleeping = value != NdisDeviceStateD0;
                if (!ApplyFilter(a)) result = NDIS_STATUS_HARD_ERRORS;
                SetEvent(a->event);
            }
            break;
        default: result = NDIS_STATUS_NOT_SUPPORTED; break;
        }
    }
    if (result == NDIS_STATUS_SUCCESS) *read = bytes;
    LeaveCriticalSection(&a->lock);
    return result;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING registry)
{
    NDIS_MINIPORT_CHARACTERISTICS characteristics = {0};
    NDIS_STATUS status;
    NdisMInitializeWrapper(&wrapper, object, registry, NULL);
    if (!wrapper) return STATUS_UNSUCCESSFUL;
    characteristics.MajorNdisVersion = 5;
    characteristics.MinorNdisVersion = 0;
    characteristics.InitializeHandler = Initialize;
    characteristics.HaltHandler = Halt;
    characteristics.SendHandler = Send;
    characteristics.ResetHandler = Reset;
    characteristics.QueryInformationHandler = Query;
    characteristics.SetInformationHandler = Set;
    status = NdisMRegisterMiniport(wrapper, &characteristics, sizeof(characteristics));
    if (status != NDIS_STATUS_SUCCESS) {
        NdisTerminateWrapper(wrapper, NULL);
        wrapper = NULL;
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

BOOL WINAPI DllEntry(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}
