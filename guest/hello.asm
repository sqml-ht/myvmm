; Tiny 16-bit real-mode guest. Loaded at guest physical address 0x1000.
bits 16
org 0x1000

start:
    mov dx, 0x3f8        ; serial port number
    mov si, msg          ; pointer to the string
.next:
    lodsb                ; AL = [SI], SI++
    test al, al          ; end of string?
    jz .done
    out dx, al           ; port write -> causes a VM exit
    jmp .next
.done:
    hlt                  ; stop -> causes a VM exit

msg: db "Hello from the guest!", 10, 0
