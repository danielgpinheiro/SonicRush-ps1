#ifndef CENSUS_ASSERT_H
#define CENSUS_ASSERT_H
void __census_assert_fail(void);
#define assert(x) ((x) ? (void)0 : __census_assert_fail())
#endif
