extern "C" int nightcap_host_icd_dep_fixture();

// Calls into the dependency so --as-needed keeps it in DT_NEEDED.
extern "C" int nightcap_host_icd_fixture() {
  return nightcap_host_icd_dep_fixture();
}
