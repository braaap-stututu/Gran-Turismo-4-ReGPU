/* Copies the race entries, ordered by rank, into per-slot tables of the screen object (shape inferred from the offsets): for entry i
 * it writes a name-like string at +4 + i*0x80 (func_005A609C of func_00445450(entry object)), a 0x10-byte record at +0x304 + i*0x10
 * (func_00445AE8), and a word at +0x454 + i*4 that is the entry's value at +0x718 when its byte at +0x5B6 is set, otherwise the
 * sentinel 0x157529FF. The index of the first entry whose flag is zero goes to +0x4A0. The list comes from *(other + 0x6C)->list, sorted
 * first by RaceEntryBase::sortByRank. What the tables are used for is unknown (probably a results display). */
#include "grid_ext.h"
struct N{char pad[0x10];N*next;int flag;char*data;char pad1c[4];char object[1];};
struct L{int count;char pad[0x10];N*head;};
struct O{char pad[0x60];L*list;};
extern "C" void RaceEntryBase__sortByRank(L*);
extern "C" char *func_00445450(char*);
extern "C" void func_005A609C(char*,char*);
extern "C" void func_00445AE8(char*,char*);
extern "C" void func_00114390(char*self,char*other){
 O*owner=*(O**)(other+0x6c);
 RaceEntryBase__sortByRank(owner->list);
 /* GT4 port: grid > 6 cars: the tables have six rows; a player placed past the sixth takes the last
    (gt4_grid_row), and +0x4A0 keeps the real place (scripts see the row, func_005C4660) */
 int player=-1;
 {N*p=owner->list->head;for(int k=0;k<owner->list->count;k++,p=p->next)if(!p->flag){player=k;break;}}
 N*node=owner->list->head;
 int index=0;
 if(owner->list->count>0){
 int sentinel=0x157529ff;
 do{
  gt4_grid_note(index,(char*)node+0x20); /* GT4 port: every car, for the entry list (src/game/runtime/grid_list.c) */
  {char*ed=node->data;gt4_grid_note_time(index,*(unsigned char*)(ed+0x5b6)?*(int*)(ed+0x718):0x157529ff);}
  int row=gt4_grid_row(index,player);
  if(row>=0){
  int*valueSlot=(int*)(self+0x454)+row;char*recordSlot=self+0x304+row*0x10;char*nameSlot=self+4+row*0x80;
  char*entryObject=(char*)node+0x20;
  func_005A609C(nameSlot,func_00445450(entryObject));
  func_00445AE8(entryObject,recordSlot);
  char*entryData=node->data;
  if(*(unsigned char*)(entryData+0x5b6))*valueSlot=*(int*)(entryData+0x718);else *valueSlot=sentinel;
  }
  if(!node->flag)*(int*)(self+0x4a0)=index;
  ++index;node=node->next;
 }while(index<owner->list->count);
 }
}
