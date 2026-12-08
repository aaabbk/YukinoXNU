/*
 * Symbols a newer XNU source generation dropped while a component this port
 * still builds keeps calling them. Guarded by the generation macro the build
 * sets, so the 8796 build keeps using the real implementations.
 */
#if defined(YUKINO_XNU_12377)
#include <sys/types.h>
#include <sys/vnode.h>
#include <sys/time.h>
#include <stdint.h>

/*
 * 12377 removed nspace_snapshot_event() together with the snapshot event
 * plumbing, but Apple's HFS still calls it to announce a link or unlink. The
 * event is advisory, so a no-op keeps the filesystem correct.
 */
int
nspace_snapshot_event(vnode_t vp, time_t ctime, uint64_t op_type, void *arg)
{
	(void)vp;
	(void)ctime;
	(void)op_type;
	(void)arg;
	return 0;
}
#endif /* YUKINO_XNU_12377 */
