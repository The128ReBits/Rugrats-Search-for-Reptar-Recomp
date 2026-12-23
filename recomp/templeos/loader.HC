//Rugrats loader. The AT-sign names are filled in by build.py.
Option(OPTf_WARN_UNUSED_VAR,OFF);
#define GW 640
#define GH 480
CDC *g_dc=DCNew(GW,GH);
CDrv *g_dv=Let2Drv('U');
I64 g_frames=0;

U0 RdBlks(U8 *buf,I64 blk,I64 cnt)
{
  BlkRead(g_dv,buf,blk,cnt);
}

CDrv *g_sv=NULL; //the save disk: second IDE disk, drive C, only if it has our marker

I64 SvRead(U8 *buf,I64 blk,I64 cnt)
{
  I64 res=FALSE;
  try
    res=BlkRead(g_sv,buf,g_sv->drv_offset+blk,cnt);
  catch
    Fs->catch_except=TRUE;
  return res;
}

I64 SvWrite(U8 *buf,I64 blk,I64 cnt)
{
  I64 res=FALSE;
  try
    res=BlkWrite(g_sv,buf,g_sv->drv_offset+blk,cnt);
  catch
    Fs->catch_except=TRUE;
  return res;
}

U0 SvMount()
{
  CBlkDev *bd;
  U8 buf[512];
  g_sv=Let2Drv('C',FALSE);
  if (!g_sv) {
    bd=BlkDevNextFreeSlot('C',BDT_ATA);
    bd->unit=1;
    bd->base0=0x1F0;
    bd->base1=0x3F6;
    if (BlkDevAdd(bd,,FALSE,FALSE))
      g_sv=Let2Drv('C',FALSE);
  }
  if (g_sv && (!SvRead(buf,0,1) || StrCmp(buf,"RUGRATS TEMPLEOS SAVE DISK 1")))
    g_sv=NULL;
  if (g_sv)
    "Save disk found\n";
  else
    "No save disk: the game can't save\n";
}

U0 DrawIt(CTask *task,CDC *dc)
{
  GrBlot(dc,-task->pix_left-task->scroll_x,-task->pix_top-task->scroll_y,g_dc);
}

U0 CbFrame(U8 *pix,CBGR48 *pal,I64 num)
{
  I64 i;
  MemCpy(g_dc->body,pix,GW*GH);
  for (i=0;i<16;i++)
    GrPaletteColorSet(i,pal[i]);
  g_frames=num.u32[0]+1;
  if (num.u32[1])
    Yield; //the sound queue is low: catch up
  else
    Refresh;
}

U0 CbLog(U8 *st,I64 a,I64 b)
{
  "%s",st;
}

I64 CbUSec(I64 a,I64 b,I64 c)
{
  return ToI64(tS*1000000.0);
}

#define NKEYS 15
I64 g_ksc[NKEYS],g_kbit[NKEYS],g_nk=0; //scan code -> bit (tos.h, keys)

U0 KeyAdd(I64 sc,I64 bit)
{
  g_ksc[g_nk]=sc;
  g_kbit[g_nk++]=bit;
}
KeyAdd(SC_CURSOR_UP,0x10);
KeyAdd(SC_CURSOR_RIGHT,0x20);
KeyAdd(SC_CURSOR_DOWN,0x40);
KeyAdd(SC_CURSOR_LEFT,0x80);
KeyAdd(SC_ENTER,0x08);
KeyAdd(Char2ScanCode('z'),0x4000);
KeyAdd(Char2ScanCode('x'),0x2000);
KeyAdd(Char2ScanCode('a'),0x8000);
KeyAdd(Char2ScanCode('s'),0x1000);
KeyAdd(SC_ESC,0x10000);
KeyAdd(SC_F1,0x20000);
KeyAdd(Char2ScanCode('j'),0x40000);
KeyAdd(Char2ScanCode('l'),0x80000);
KeyAdd(Char2ScanCode('i'),0x100000);
KeyAdd(Char2ScanCode('k'),0x200000);

I64 CbKeys(I64 a,I64 b,I64 c)
{
  I64 k=0,ev=0,i,ch,sc;
  while (ScanKey(&ch,&sc)) //also catches a tap shorter than a frame
    for (i=0;i<g_nk;i++)
      if ((sc.u8[0]&0x7F)==(g_ksc[i]&0x7F)) ev|=g_kbit[i];
  for (i=0;i<g_nk;i++)
    if (Bt(kbd.down_bitmap,g_ksc[i])) k|=g_kbit[i];
  return k|ev<<32;
}

U0 RunC(I64 *tab)
{
  I64 (*fp)(I64 *tab);
  fp=tab[10];
  (*fp)(tab);
}

U8 *g_icon=NULL; //the game's icon, a sprite

U0 IconLoad()
{
  U8 *b=MAlloc(65536);
  I32 *p=b;
  CDC *dc;
  RdBlks(b,@ICONBLK@,128);
  if (0<p[0]<=640 && 0<p[1]<=480) {
    dc=DCNew(p[0],p[1]);
    MemCpy(dc->body,b+8,p[0]*p[1]);
    g_icon=DC2Sprite(dc);
    DCDel(dc);
  }
  Free(b);
}

U0 Icon()
{//Show the icon; a click on it starts the game.
  I64 i;
  if (g_icon) {
    "\n";
    Sprite(g_icon,"$$SP+X,\"\",BI=%d,LM=\"Rugrats;\\n\"$$");
    for (i=0;i<@ICONROWS@;i++)
      "\n";
    "$$MA+X,\"Rugrats\",LM=\"Rugrats;\\n\"$$  (click to play)\n";
  }
}

U0 Rugrats(I64 frames=0,Bool save=FALSE)
{
  I64 tab[12],i,n;
  "Drive: offset %d, size %d blocks\n",g_dv->drv_offset,g_dv->size;
  g_dv->drv_offset=0;
  g_dv->size=@NBLKS@;
  U8 *mem=CAlloc(@TOTAL@+4096),*img=(mem+4095)&~4095,*dir=MAlloc(65536);
  "Loading @IMGK@ KB of C code at %X\n",img;
  for (i=0;i<@IMGBLKS@;i+=n) {
    n=MinI64(128,@IMGBLKS@-i);
    RdBlks(img+i*512,@IMGBLK@+i,n);
  }
  RdBlks(dir,@DIRBLK@,8);
  MemSet(img+@IMGSIZE@,0,@IMGBLKS@*512-@IMGSIZE@);
  tab[0]=&RdBlks;
  tab[1]=&CbFrame;
  tab[2]=&CbLog;
  tab[3]=&CbUSec;
  tab[4]=&CbKeys;
  tab[5]=frames|save<<32;
  tab[6]=dir;
  tab[7]=@NFILES@;
  SvMount;
  SettingsPush;
  WinBorder(OFF);
  WinMax;
  Fs->draw_it=&DrawIt;
  tab[8]=tab[9]=0;
  if (g_sv) {
    tab[8]=&SvRead;
    tab[9]=&SvWrite;
  }
  tab[10]=img;
  tab[11]=text.font;
  F64 t0=tS;
  CallStkGrow(0x800000,0x1000000,&RunC,tab);
  SettingsPop;
  FlushMsgs;
  Free(mem);
  Free(dir);
  "Back in HolyC after %d frames, %.1f per second\n",g_frames,g_frames/(tS-t0);
  Icon;
}
IconLoad;
"Loader ready\n";
Icon;
