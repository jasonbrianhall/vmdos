/* IDETEST.COM: the primary IDE channel's hard disk (ide.c), driven by
   PIO as an IDE driver does, with IRQ 14: reads, writes, multiple mode, CHS
   and LBA, bus master DMA, errors, resets. A line per command: the registers after it, how
   many IRQs came, a checksum of the data. It writes to the last 1300 sectors of the first partition: only for a test disk (the first 16 are put back).
   Runs without DOS too (tests/idetest.sh boots it on QEMU's own IDE disk: a
   controller made by others has to print the same lines), then on COM1.
     gcc -m16 -march=i386 -Os -ffreestanding -fno-pic ... (tests/idetest.sh) */
__asm__(".code16gcc\n.section .start,\"ax\"\n"
        "push %cs\npop %ds\npush %cs\npop %es\nxor %eax,%eax\nmov %cs,%ax\nmov %ax,%ss\nmovl $0xFFF0,%esp\ncalll cmain\n"
        "movw $0x4C00,%ax\nint $0x21\n.text\n"
        ".globl isr\nisr: pushw %ax\nincw %cs:irqs\nmovb $0x20,%al\noutb %al,$0xA0\noutb %al,$0x20\npopw %ax\niretw\n");
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned u32;
#define B 0x1F0
volatile u16 irqs; extern u8 isr[];
static int dos;
static u8 inb(u16 p){u8 v;__asm__ volatile("inb %1,%0":"=a"(v):"Nd"(p));return v;}
static u16 inw(u16 p){u16 v;__asm__ volatile("inw %1,%0":"=a"(v):"Nd"(p));return v;}
static u32 inl(u16 p){u32 v;__asm__ volatile("inl %1,%0":"=a"(v):"Nd"(p));return v;}
static void outb(u16 p,u8 v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p));}
static void outw(u16 p,u16 v){__asm__ volatile("outw %0,%1"::"a"(v),"Nd"(p));}
static void putc(char c){
    if(dos){__asm__ volatile("int $0x21"::"a"(0x200),"d"(c):"cc");return;}
    while(!(inb(0x3FD)&0x20));
    outb(0x3F8,c);
}
static void puts(const char*s){while(*s)putc(*s++);}
static void hex(u32 v,int n){while(n--)putc("0123456789abcdef"[(v>>(4*n))&15]);}
static int addr; static u8 buf[8192], keep[8192]; static u16 blocks;
static u32 sum(const u8*p,u32 n){u32 s=1;while(n--)s=s*31+*p++;return s;}
static u8 wait(void){u32 n=2000000;u8 s;for(inb(0x3F6),inb(0x3F6),inb(0x3F6),inb(0x3F6);(s=inb(0x3F6))&0x80&&--n;);return s;}
static void wait_irq(u16 was){u32 n=3000000;while(irqs==was&&--n)inb(0x3F6);}
static void regs(u8 dh,u32 a,u8 n,u8 f){
    outb(B+6,dh|((a>>24)&15));wait();outb(B+1,f);outb(B+2,n);outb(B+3,a);outb(B+4,a>>8);outb(B+5,a>>16);}
static void show(const char*w,u32 s){
    puts(w);putc(' ');hex(inb(B+7)&0xE9,2);putc(' ');hex(inb(B+7)&1?inb(B+1):0,2);putc(' ');   /* (not DSC, CORR, IDX) */
    if(addr)for(int i=2;i<7;i++)hex(inb(B+i),2);else puts("-");      /* (after a transfer: the last sector here, one more on QEMU) */
    puts(" irq ");hex(irqs,2);puts(" blocks ");hex(blocks,2);putc(' ');hex(s,8);puts("\r\n");}
/* one command: per sectors a block; dir 0 none, 1 in, 2 out; w: bytes per access */
static void cmd(const char*nm,u8 c,u8 dh,u32 a,u8 n,u8 f,int dir,u32 per,int w){
    u32 left=c==0xEC?1:n?n:256,at=0,ck=0; irqs=0;blocks=0;
    regs(dh,a,n,f);
    u16 was=irqs; outb(B+7,c);
    if(dir==2){
        while(left&&(wait()&9)==8){
            u32 k=left<per?left:per; was=irqs;
            for(u32 i=0;i<k*256;i++,at+=2)outw(B,buf[at&8191]|buf[(at&8191)+1]<<8);
            left-=k;blocks++;wait_irq(was);inb(B+7);
        }
    }else if(dir==1){
        while(left){
            wait_irq(was);u8 s=wait();was=irqs;inb(B+7);
            if((s&9)!=8)break;
            u32 k=left<per?left:per;
            for(u32 i=0;i<k*512;i+=w,at+=w){
                if(w==4)*(u32*)(buf+(at&8191))=inl(B);else *(u16*)(buf+(at&8191))=inw(B);
                if((at&511)==512-w)ck=ck*31+sum(buf+(at&7680),512);
            }
            left-=k;blocks++;
        }
        wait();
    }else{wait_irq(was);wait();}
    for(volatile u32 i=0;i<20000;i++);
    addr=!dir&&c!=0x40;show(nm,c==0xEC?0:ck);
}
/* ---- bus master DMA, through the PCI function (PIIX) ---- */
static void outl(u16 p,u32 v){__asm__ volatile("outl %0,%1"::"a"(v),"Nd"(p));}
static u32 prd[130]; static u16 bm; static u32 base;           /* base: linear address of our segment */
static u32 cfg(u32 df,int r){outl(0xCF8,0x80000000u|df<<8|r);return inl(0xCFC);}
static int npr; static u32 fixed;
static void piece(u32 a,u32 n){                                /* not across 64 KB */
    while(n){u32 k=0x10000-(a&0xFFFF);if(k>n)k=n;prd[npr++]=a;prd[npr++]=k&0xFFFF;a+=k;n-=k;}
}
/* sect sectors at a, the 8 KB buffer over and over in pieces of about sz bytes; extra: a table that much too long */
static void dma(const char*nm,int wr,u32 a,u32 sect,u32 sz,u32 extra,int first){
    u32 n=sect*512+extra,at=0; npr=0;irqs=0;
    while(n){u32 k=sz;if(k>n)k=n;if(k>8192-at)k=8192-at;piece((fixed?fixed:base+(u32)buf)+at,k);at=(at+k)&8191;n-=k;}
    prd[npr-1]|=0x80000000u;
    outb(bm,wr?0:8);outb(bm+2,inb(bm+2)|6);outl(bm+4,base+(u32)prd);
    if(first)outb(bm,wr?1:9);
    regs(0xE0,a,(u8)sect,0);outb(B+7,wr?0xCA:0xC8);
    if(!first)outb(bm,wr?1:9);
    wait_irq(0);u8 s=wait(),b=inb(bm+2);outb(bm,0);outb(bm+2,inb(bm+2)|6);inb(B+7);
    puts(nm);putc(' ');hex(s&0xE9,2);puts(" bm ");hex(b&7,2);putc(' ');hex(inb(bm+2)&7,2);puts(" irq ");hex(irqs,2);
    putc(' ');hex(wr?0:sum(buf,8192),8);puts("\r\n");
}
static void dma_tests(u32 r,u32 e){
    u32 f=0;
    for(u32 d=0;d<256&&!f;d++){
        if((cfg(d,0)&0xFFFF)!=0xFFFF&&cfg(d,8)>>16==0x0101)f=d+1;
    }
    if(!f){puts("no PCI IDE controller (idedma=off?)\r\n");return;}
    f--;puts("PCI IDE ");hex(cfg(f,0),8);putc(' ');hex(cfg(f,8)>>8,6);puts("\r\n");
    bm=cfg(f,0x20)&0xFFF0;
    if(!bm){bm=0xD2C0;outl(0xCF8,0x80000020u|f<<8);outl(0xCFC,bm);}
    outl(0xCF8,0x80000004u|f<<8);outw(0xCFC,inw(0xCFC)|5);
    cmd("DMA mode 2  ",0xEF,0xE0,0,0x22,3,0,0,0);
    dma("DMA read 16 ",0,r,16,8192,0,0);
    dma("in pieces   ",0,r+3,16,1022,0,0);
    dma("read 256    ",0,r,256,8192,0,0);
    dma("read 1      ",0,r+77,1,512,0,0);
    dma("master first",0,r+40,16,4096,0,1);
    dma("table longer",0,r+50,8,4096,512,0);
    for(int i=0;i<8192;i++)buf[i]=(u8)(i*3+(i>>8)+7);
    dma("DMA write 16",1,e+16,16,8192,0,0);
    cmd("back, PIO   ",0xC4,0xE0,e+16,16,0,1,16,2);
    for(int i=0;i<8192;i++)buf[i]=(u8)(i*9+(i>>6)+1);
    dma("in pieces   ",1,e+16,16,770,0,0);
    for(int i=0;i<8192;i++)buf[i]=0;
    dma("back        ",0,e+16,16,2048,0,0);
    {   /* memory above 1 MB: not in V86 mode, where a wrong address must do nothing */
        u16 msw;__asm__("smsw %0":"=r"(msw));
        for(int i=0;i<8192;i++)buf[i]=0;
        fixed=msw&1?0x00200000:0x02000000;
        if(msw&1){dma("no memory   ",0,r,16,8192,0,0);fixed=0xF0000000;dma("no memory   ",1,e+16,16,8192,0,0);fixed=0;}
        else{dma("to 32 MB    ",0,r+9,16,8192,0,0);dma("from 32 MB  ",1,e+40,16,8192,0,0);fixed=0;dma("back        ",0,e+40,16,8192,0,0);}
    }
    dma("write 64    ",1,r+500,64,8192,0,0);
    dma("back        ",0,r+500,64,8192,0,0);
}
static u32 rd32(const u8*p){return *(const u32*)p;}
__attribute__((used)) void cmain(void){
    fixed=0;                                                   /* (DOS doesn't clear our .bss) */
    dos=*(volatile u16*)0==0x20CD;
    if(!dos){outb(0x3F9,0);outb(0x3FB,3);outb(0x3FC,3);}
    u16 seg;__asm__("mov %%cs,%0":"=r"(seg));
    u32 old;
    __asm__ volatile("cli\npushw %%es\nxorw %%ax,%%ax\nmovw %%ax,%%es\nmovl %%es:0x1D8,%0\nmovl %1,%%es:0x1D8\npopw %%es\nsti":"=&d"(old):"c"((u32)seg<<16|(u16)(u32)isr):"eax");
    u8 m1=inb(0x21),m2=inb(0xA1); outb(0x21,m1&~4);outb(0xA1,m2&~0x40);
    outb(0x3F6,0);
    outb(B+6,0xE0);
    if(inb(B+7)==0xFF||!(wait()&0x40)){puts("no IDE disk at 1F0h (ide=off?)\r\n");goto out;}
    cmd("sector 0    ",0x20,0xE0,0,1,0,1,1,2);
    u32 p=rd32(buf+454),pn=rd32(buf+458),e=p+pn-264,r=e-1024;
    puts("partition ");hex(p,8);putc(' ');hex(pn,8);puts("\r\n");
    cmd("identify    ",0xEC,0xE0,0,0,0,1,1,2);      
    u32 total=rd32(buf+120);
    puts("sectors ");hex(total,8);puts("\r\n");
    cmd("boot sector ",0x20,0xE0,p,1,0,1,1,2);
    cmd("read 32-bit ",0x20,0xE0,p,1,0,1,1,4);
    cmd("read 5      ",0x20,0xE0,p,5,0,1,1,2);
    cmd("read 256    ",0x20,0xE0,r,0,0,1,1,2);
    cmd("CHS 0/33/3  ",0x20,0xA0|0,0x000003|(1u<<8),2,0,1,1,2);
    cmd("set params  ",0x91,0xAF,0,63,0,0,0,0);
    cmd("CHS 2/15/63 ",0x20,0xAF,63|2<<8,3,0,1,1,2);
    cmd("multiple 16 ",0xC6,0xA0,0,16,0,0,0,0);
    cmd("read mult 40",0xC4,0xE0,r,40,0,1,16,2);
    cmd("read mult 0 ",0xC4,0xE0,r+7,0,0,1,16,4);
    for(int i=0;i<8192;i++)keep[i]=0;
    cmd("keep        ",0xC4,0xE0,e,16,0,1,16,2);
    for(int i=0;i<8192;i++){keep[i]=buf[i];buf[i]=(u8)(i*7+(i>>8)*13+5);}
    cmd("write 16    ",0x30,0xE0,e,16,0,2,1,2);
    cmd("back        ",0x20,0xE0,e,16,0,1,1,2);
    for(int i=0;i<8192;i++)buf[i]=(u8)(i*11+(i>>7)+1);
    cmd("write mult  ",0xC5,0xE0,e,16,0,2,16,2);
    cmd("back        ",0xC4,0xE0,e,16,0,1,16,2);
    for(int i=0;i<8192;i++)buf[i]=(u8)(i*5+(i>>9)+3);
    cmd("write m. 40 ",0xC5,0xE0,e+16,40,0,2,16,2);
    cmd("back        ",0x20,0xE0,e+16,40,0,1,1,4);
    cmd("flush       ",0xE7,0xE0,0,0,0,0,0,0);
    cmd("verify      ",0x40,0xE0,p,20,0,0,0,0);
    cmd("last sector ",0x20,0xE0,total-1,1,0,1,1,2);
    cmd("bad command ",0x55,0xE0,0,0,0,0,0,0);
    cmd("bad multiple",0xC6,0xE0,0,5,0,0,0,0);
    regs(0xEF,0x0FFFFFF0,1,0);outb(B+7,0x20);puts("bad read ");hex(wait()&9,2);puts("\r\n");
    cmd("PIO 4       ",0xEF,0xE0,0,0x0C,3,0,0,0);
    cmd("power mode  ",0xE5,0xE0,0,0,0,0,0,0);
    __asm__("mov %%cs,%0":"=r"(seg));base=(u32)seg<<4;
    cmd("multiple 16 ",0xC6,0xA0,0,16,0,0,0,0);
    dma_tests(r,e);
    /* no interrupts wanted */
    outb(0x3F6,2);irqs=0;regs(0xE0,p,1,0);outb(B+7,0x20);wait();for(int i=0;i<256;i++)inw(B);
    puts("nIEN irqs ");hex(irqs,2);puts("\r\n");
    /* no second drive */
    outb(0x3F6,0);outb(B+6,0xF0);wait();puts("slave ");hex(inb(B+7),2);puts("\r\n");
    outb(0x3F6,4);for(volatile u32 i=0;i<20000;i++);outb(0x3F6,0);wait();outb(B+6,0xA0);wait();
    irqs=0;blocks=0;addr=1;show("soft reset  ",0);
    for(int i=0;i<8192;i++)buf[i]=keep[i];
    cmd("put back    ",0x30,0xE0,e,16,0,2,1,2);
    cmd("identify    ",0xEC,0xE0,0,0,0,1,1,2);
    puts("end\r\n");
out:
    outb(0x21,m1);outb(0xA1,m2);
    __asm__ volatile("cli\npushw %%es\nxorw %%ax,%%ax\nmovw %%ax,%%es\nmovl %0,%%es:0x1D8\npopw %%es\nsti"::"d"(old):"eax");
    if(!dos)for(;;)__asm__("cli;hlt");
}
