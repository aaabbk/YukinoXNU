/*
 * Declarations a newer XNU generation dropped while components this port builds
 * still reference them. The wrapper force-includes this header for C and C++
 * translation units when YUKINO_XNU_SOURCE names a generation past 8796, so the
 * shim covers providers (HFS, kexts) whose sources are staged, not patched.
 */
#ifndef _YUKINO_12377_H_
#define _YUKINO_12377_H_

#ifdef __cplusplus
extern "C" {
#endif

struct vnode;
struct timeval;

/* Removed with the snapshot event plumbing; HFS still announces links. */
int nspace_snapshot_event(struct vnode *vp, long ctime, unsigned long long op_type, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* _YUKINO_12377_H_ */
