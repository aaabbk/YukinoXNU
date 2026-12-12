/* Native SCSI execution: completed device conditions never reset UFS. */
#include <lk/ufs.h>
#include <lk/endian.h>
#include <lk/memory.h>

static int request_sense(struct lk_ufs_host *host,unsigned char lun)
{
    unsigned char data[18],cdb[6]={3,0,0,0,sizeof(data),0};
    struct lk_ufs_host previous=*host;
    int error=lk_ufs_scsi_read(host,lun,cdb,6,data,sizeof(data));
    if(!host->ready)return error; /* retain an actual transport failure */
    unsigned received=host->transferred;
    *host=previous;
    if(!error){lk_ufs_decode_sense(host,data,received);host->sense_from_request=1;}
    return 0;
}
static int execute(struct lk_ufs_host *host,unsigned char lun,const unsigned char *cdb,
                   unsigned size,void *out,lk_u32 bytes,int writing)
{
    lk_u64 start=host->io.time_us(host->io.context);
    host->retries=0;
    int error,activated=0;
    for(unsigned attempt=0;;++attempt){
        error=writing ? lk_ufs_scsi_write(host,lun,cdb,size,out,bytes):lk_ufs_scsi_read(host,lun,cdb,size,out,bytes);
        if(!error || !host->ready)return error;
        if(host->scsi_status==2 && !host->sense_valid){
            int recovered=request_sense(host,lun);if(recovered)return recovered;
        }
        if(!host->ready)return error;
        int initialize=host->scsi_status==2 && host->sense_valid && host->sense_key==2 &&
            host->asc==4 && host->ascq==2 && !activated;
        if(initialize){
            error=lk_ufs_device_activate(host);if(error)return error;
            activated=1;
        }
        int attention=host->scsi_status==2 && host->sense_valid && host->sense_key==6;
        int waiting=initialize || (host->scsi_status==2 && host->sense_valid && host->sense_key==2 && host->asc==4 &&
            (host->ascq==1 || host->ascq==7 || host->ascq==0xa));
        int busy=host->scsi_status==8 || host->scsi_status==0x28;
        if(!attention && !waiting && !busy)return error;
        if(attempt>=31 || host->io.time_us(host->io.context)-start>=5000000U)
            return LK_BLOCK_TIMEOUT;
        ++host->retries;
        if(!attention){
            lk_u64 pause=host->io.time_us(host->io.context);
            while(host->io.time_us(host->io.context)-pause<100000U){}
        }
    }
}
static int illegal_command(const struct lk_ufs_host *host)
{return host->ready && host->scsi_status==2 && host->sense_valid && host->sense_key==5 &&
    (host->asc==0x20 || host->asc==0x24);}
static int read_blocks(void *context,lk_u64 lba,lk_u32 count,void *out)
{
    struct lk_ufs_device *d=context;
    if(!out || !count || lba>d->blocks || count>d->blocks-lba)return LK_BLOCK_INVALID;
    unsigned char *p=out;
    while(count){
        lk_u32 n=count>0x100000U/d->block_size ? 0x100000U/d->block_size:count;
        unsigned char cdb[16]={0x88};
        for(unsigned i=0;i<8;++i)cdb[2+i]=(unsigned char)(lba>>(56-i*8));
        for(unsigned i=0;i<4;++i)cdb[10+i]=(unsigned char)(n>>(24-i*8));
        int fits10=lba<=0xffffffffU && n<=0xffff && n-1<=0xffffffffU-lba;
        int error;
        if(d->read10 && fits10)error=LK_BLOCK_UNSUPPORTED;
        else error=execute(d->host,d->lun,cdb,16,p,n*d->block_size,0);
        if((d->read10 || (error && illegal_command(d->host))) && fits10){
            unsigned char read10[10]={0x28};
            for(unsigned i=0;i<4;++i)read10[2+i]=(unsigned char)(lba>>(24-i*8));
            read10[7]=(unsigned char)(n>>8);read10[8]=(unsigned char)n;
            error=execute(d->host,d->lun,read10,10,p,n*d->block_size,0);
            if(!error)d->read10=1;
        }
        if(error)return error;
        lba+=n;count-=n;p+=n*d->block_size;
    }
    return 0;
}
int lk_ufs_device_open(struct lk_ufs_host *host,unsigned char lun,struct lk_ufs_device *dev,struct lk_block *disk)
{
    if(!host || !dev || !disk || lun>7 || !host->ready)return LK_BLOCK_INVALID;
    memset(dev,0,sizeof(*dev));memset(disk,0,sizeof(*disk));
    const unsigned char ready[6]={0};
    int error=execute(host,lun,ready,6,0,0,0);if(error)return error;
    unsigned char capacity[32],cdb[16]={0x9e,0x10};cdb[13]=32;
    error=execute(host,lun,cdb,16,capacity,32,0);
    lk_u64 last;lk_u32 block_size;
    if(error && illegal_command(host)){
        const unsigned char cap10[10]={0x25};
        error=execute(host,lun,cap10,10,capacity,8,0);if(error)return error;
        last=lk_read_be32(capacity);block_size=lk_read_be32(capacity+4);
        if(last==0xffffffffU)return LK_BLOCK_UNSUPPORTED;
    }else{
        if(error)return error;
        last=(lk_u64)lk_read_be32(capacity)<<32|lk_read_be32(capacity+4);
        block_size=lk_read_be32(capacity+8);
    }
    if(last==~(lk_u64)0 || block_size<512 || block_size>4096 || (block_size&(block_size-1)) || last+1>~(lk_u64)0/block_size)
        return LK_BLOCK_UNSUPPORTED;
    *dev=(struct lk_ufs_device){.host=host,.blocks=last+1,.block_size=block_size,.lun=lun};
    *disk=(struct lk_block){dev,last+1,block_size,read_blocks,0,0};
    return 0;
}

static int write_blocks(void *context,lk_u64 lba,lk_u32 count,const void *input)
{
    struct lk_ufs_device *d=context;
    if(!input || !count || !d->write_count || lba<d->write_first ||
       lba-d->write_first>d->write_count || count>d->write_count-(lba-d->write_first))return LK_BLOCK_INVALID;
    const unsigned char *data=input;
    while(count){
        lk_u32 n=count>0x100000U/d->block_size ? 0x100000U/d->block_size:count;
        /* 和 vendor（Linux sd）一致：LBA 装得进 32 位就用 WRITE(10)，装不下才用
         * WRITE(16)。原来默认发 WRITE(16) 只有"设备报非法命令"时才回落到 10，
         * 这对某些颗粒是反的：16 字节 CDB 被接受但行为异常时我们永远看不到。 */
        int fits10=lba<=0xffffffffU && n<=0xffff && n-1<=0xffffffffU-lba;
        unsigned char c10[10]={0x2a};
        for(unsigned i=0;i<4;++i)c10[2+i]=(unsigned char)(lba>>(24-i*8));
        c10[7]=(unsigned char)(n>>8);c10[8]=(unsigned char)n;
        unsigned char c16[16]={0x8a};
        for(unsigned i=0;i<8;++i)c16[2+i]=(unsigned char)(lba>>(56-i*8));
        for(unsigned i=0;i<4;++i)c16[10+i]=(unsigned char)(n>>(24-i*8));
        int error;
        if(fits10){
            error=execute(d->host,d->lun,c10,10,(void *)data,n*d->block_size,1);
            if(error && illegal_command(d->host))
                error=execute(d->host,d->lun,c16,16,(void *)data,n*d->block_size,1);
        }else{
            error=execute(d->host,d->lun,c16,16,(void *)data,n*d->block_size,1);
        }
        if(error)return error; /* never retry an ambiguous transport completion */
        lba+=n;count-=n;data+=n*d->block_size;
    }
    return 0;
}
static int flush_device(void *context)
{
    struct lk_ufs_device *d=context;
    if(!d->write_count)return LK_BLOCK_READ_ONLY;
    /* 先用 SYNCHRONIZE CACHE(10)；某些颗粒只认 (16) 版，报非法命令时回落。 */
    const unsigned char cdb[10]={0x35};
    int error=execute(d->host,d->lun,cdb,10,0,0,1);
    if(error && illegal_command(d->host)){
        const unsigned char cdb16[16]={0x91};
        error=execute(d->host,d->lun,cdb16,16,0,0,1);
    }
    return error;
}
/* 关掉设备的写缓存（caching page 0x08 的 WCE 位）。
 *
 * 为什么需要：WRITE 完成只代表数据进了设备缓存；SYNCHRONIZE CACHE 理论上会
 * 把它刷到介质，可是这台机器上"写→刷→读回一致(v=0)"之后热复位，Android 侧
 * 读同一位置仍是全零。与其继续赌 0x35 被谁吞掉，不如把设备切成写直达：之后
 * 每一笔 WRITE 都必须落到介质才算完成。MODE SELECT(10)（PF=1）：8 字节 mode
 * header（block descriptor length = 0）+ 20 字节 page 8，page[2]=0 即
 * WCE=0、RCD=0。 */
int lk_ufs_device_disable_cache(struct lk_ufs_device *d)
{
    if(!d || !d->host || !d->host->ready)return LK_BLOCK_INVALID;
    unsigned char page[28];
    memset(page,0,sizeof(page));
    page[8]=0x08;page[9]=0x12;           /* page code 8, length 0x12 */
    unsigned char cdb[10]={0x55,0x10,0,0,0,0,0,(unsigned char)(sizeof(page)>>8),
        (unsigned char)sizeof(page),0};
    return execute(d->host,d->lun,cdb,10,page,sizeof(page),1);
}
/* Write Booster 是设备侧的 SLC 暂存区，和写缓存（WCE）是两套机制：
 * 关了 WCE 也可能还在往 WB 缓冲里写。日志要跨热复位取证，所以先把
 * fWriteBoosterEn 清掉（没有使能就不用发）。 */
int lk_ufs_device_wb_disable(struct lk_ufs_device *d,int *was_on)
{
    int on=0, error;
    if(!d || !d->host)return LK_BLOCK_INVALID;
    if(was_on)*was_on=-1;
    /* 设备管理命令不属于任何 LUN：vendor 的 ufshcd_compose_dev_cmd()
     * 明确写 lrbp->lun = 0。 */
    error=lk_ufs_query_flag(d->host,0,0x05,0x0e,0,&on);
    if(error)return error;
    if(was_on)*was_on=on;
    if(!on)return 0;
    return lk_ufs_query_flag(d->host,0,0x07,0x0e,0,0);
}
/* 比 SYNCHRONIZE CACHE 更硬的一步：START STOP UNIT(0x1B) 让设备停下来。
 *
 * 规范里 STOP 要求设备把缓存里的一切刷到介质、然后进 standby；再 START 起来。
 * 我们对 0x35 的返回值已经不敢全信（命令成功、热复位后数据却没了），所以
 * 加这一步：设备如果连"停一下再起"都保不住数据，那就不是刷新策略的问题，
 * 而是写根本没落到介质，得回头查写路径。 */
int lk_ufs_device_flush_unit(struct lk_ufs_device *d)
{
    if(!d || !d->write_count)return LK_BLOCK_READ_ONLY;
    const unsigned char stop[6]={0x1b,0,0,0,0,0};    /* START=0 */
    int error=execute(d->host,d->lun,stop,6,0,0,1);
    const unsigned char start[6]={0x1b,0,0,0,1,0};   /* START=1 */
    int error2=execute(d->host,d->lun,start,6,0,0,1);
    return error ? error : error2;
}
int lk_ufs_device_enable_writes(struct lk_ufs_device *d,struct lk_block *disk,lk_u64 first,lk_u64 count)
{
    if(!d || !disk || disk->context!=d || disk->read!=read_blocks || first<2 || !count ||
       first>=d->blocks || count>d->blocks-first || d->write_count)return LK_BLOCK_INVALID;
    d->write_first=first;d->write_count=count;
    disk->write=write_blocks;disk->flush=flush_device;return 0;
}
