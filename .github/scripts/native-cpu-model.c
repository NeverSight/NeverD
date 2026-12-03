#include <cpuid.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(void) {
  unsigned int a, b, c, d;
  if (!__get_cpuid(0x80000008, &a, &b, &c, &d))
    return 1;
  printf("runner_address_leaf=%08x\n", a);
  int kvm = open("/dev/kvm", O_RDONLY | O_CLOEXEC);
  if (kvm < 0) {
    perror("open /dev/kvm");
    return 1;
  }
  const unsigned int capacity = 256;
  struct kvm_cpuid2 *features = calloc(1, sizeof(*features) +
                                        capacity * sizeof(features->entries[0]));
  if (!features)
    return 1;
  features->nent = capacity;
  if (ioctl(kvm, KVM_GET_SUPPORTED_CPUID, features) < 0) {
    perror("KVM_GET_SUPPORTED_CPUID");
    return 1;
  }
  int found = 0;
  for (unsigned int i = 0; i < features->nent; ++i) {
    const struct kvm_cpuid_entry2 *e = &features->entries[i];
    if (e->function == 0x80000008) {
      printf("kvm_address_leaf=%08x\n", e->eax);
      ++found;
    }
  }
  free(features);
  close(kvm);
  return found == 1 ? 0 : 1;
}
