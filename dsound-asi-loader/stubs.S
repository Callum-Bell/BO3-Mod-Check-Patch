    .text
    .globl DirectSoundCreate
DirectSoundCreate:
    jmp *g_real+0(%rip)
    .globl DirectSoundEnumerateA
DirectSoundEnumerateA:
    jmp *g_real+8(%rip)
    .globl DirectSoundEnumerateW
DirectSoundEnumerateW:
    jmp *g_real+16(%rip)
    .globl DllCanUnloadNow
DllCanUnloadNow:
    jmp *g_real+24(%rip)
    .globl DllGetClassObject
DllGetClassObject:
    jmp *g_real+32(%rip)
    .globl DirectSoundCaptureCreate
DirectSoundCaptureCreate:
    jmp *g_real+40(%rip)
    .globl DirectSoundCaptureEnumerateA
DirectSoundCaptureEnumerateA:
    jmp *g_real+48(%rip)
    .globl DirectSoundCaptureEnumerateW
DirectSoundCaptureEnumerateW:
    jmp *g_real+56(%rip)
    .globl GetDeviceID
GetDeviceID:
    jmp *g_real+64(%rip)
    .globl DirectSoundFullDuplexCreate
DirectSoundFullDuplexCreate:
    jmp *g_real+72(%rip)
    .globl DirectSoundCreate8
DirectSoundCreate8:
    jmp *g_real+80(%rip)
    .globl DirectSoundCaptureCreate8
DirectSoundCaptureCreate8:
    jmp *g_real+88(%rip)
