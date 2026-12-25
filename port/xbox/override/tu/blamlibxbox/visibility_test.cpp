// blamlibxbox/visibility_test.obj: from the records 0x156de0
// @flags /TP /O2 /Oc
// The original Xbox (port/xbox/override: this file is the game's with the change below)
#include <ppcintrinsics.h>
#include <vectorintrinsics.h>
// match: 0x156de0: keep the prior declaration before the helper definitions; check 7 lost provenance without it.
#include "visibility/visibility_test.h"



static __forceinline unsigned int visibility_test_vector4_equal_int_r(__vector4 a, __vector4 b)
{
    unsigned int cr = 0;
    __vcmpequwR(a, b, &cr);
    return cr;
}

#define visibility_test_comparison_all_true(cr) (((cr) & 0x80) != 0)

static __forceinline __vector4 visibility_test_negate(__vector4 v)
{
    __vector4 sign_mask = __vspltisw(-1);
    sign_mask = __vslw(sign_mask, sign_mask);
    return __vxor(v, sign_mask);
}

// @address 0x156de0 ?visibility_volume_test_sphere_vmx@@YAJU__vector4@@0000000@Z
long visibility_volume_test_sphere_vmx(__vector4 center, __vector4 radius, __vector4 plane0, __vector4 plane1,
    __vector4 plane2, __vector4 plane3, __vector4 plane4, __vector4 plane5)
{
#if defined(HALO3_VMX_INLINE) && !defined(HALO3_64BIT)
    // Every lane of a distance (__vmsum4fp) and of the radius is the same number, so a plane is one product, in that
    // function's order, and two compares; and the first plane the sphere is wholly outside of answers, where the Xbox 360
    // made all six to spare its pipeline the branches (1.5% of the main thread on High Ground).
    const __vector4 *const planes[6] = { &plane0, &plane1, &plane2, &plane3, &plane4, &plane5 };
    long result = 2;
    for (long index = 0; index < 6; index++)
    {
        const __vector4 &plane = *planes[index];
        const float distance = (center.x * plane.x + center.y * plane.y) + (center.z * plane.z + center.w * plane.w);
        if (distance > radius.x)
            return 0;
        if (!(-radius.x > distance))
            result = 1;
    }
    return result;
#else
    __vector4 distance0 = __vmsum4fp(center, plane0);
    __vector4 distance1 = __vmsum4fp(center, plane1);
    __vector4 distance2 = __vmsum4fp(center, plane2);
    __vector4 distance3 = __vmsum4fp(center, plane3);
    __vector4 distance4 = __vmsum4fp(center, plane4);
    __vector4 distance5 = __vmsum4fp(center, plane5);
    __vector4 outside = __vcmpgtfp(distance0, radius);
    outside = __vor(outside, __vcmpgtfp(distance1, radius));
    outside = __vor(outside, __vcmpgtfp(distance2, radius));
    outside = __vor(outside, __vcmpgtfp(distance3, radius));
    outside = __vor(outside, __vcmpgtfp(distance4, radius));
    outside = __vor(outside, __vcmpgtfp(distance5, radius));
    __vector4 inside = __vcmpgtfp(visibility_test_negate(radius), distance0);
    inside = __vand(inside, __vcmpgtfp(visibility_test_negate(radius), distance1));
    inside = __vand(inside, __vcmpgtfp(visibility_test_negate(radius), distance2));
    inside = __vand(inside, __vcmpgtfp(visibility_test_negate(radius), distance3));
    inside = __vand(inside, __vcmpgtfp(visibility_test_negate(radius), distance4));
    inside = __vand(inside, __vcmpgtfp(visibility_test_negate(radius), distance5));
    if (visibility_test_comparison_all_true(visibility_test_vector4_equal_int_r(outside, __vspltisw(-1))))
        return 0;
    return visibility_test_comparison_all_true(visibility_test_vector4_equal_int_r(inside, __vspltisw(-1))) ? 2 : 1;
#endif
}
