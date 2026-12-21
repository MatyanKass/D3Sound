/* Материалы и предрасчёт поверхностей. */
#include "acoustics.h"

static const struct { const char *name; d3s_material m; } table[D3S_MAT_BUILTIN_COUNT] = {
#include "materials_table.inc"
};

const d3s_material *d3s_material_builtin(int id) {
  return id >= 0 && id < D3S_MAT_BUILTIN_COUNT ? &table[id].m : NULL;
}

const char *d3s_material_name(int id) {
  return id >= 0 && id < D3S_MAT_BUILTIN_COUNT ? table[id].name : NULL;
}

int d3s_material_find(const char *name) {
  int i;
  if (!name) return -1;
  for (i = 0; i < D3S_MAT_BUILTIN_COUNT; i++) if (!strcmp(table[i].name, name)) return i;
  return -1;
}

int d3s_material_valid(const d3s_material *m) {
  int b;
  for (b = 0; b < D3S_BANDS; b++) {
    /* сравнения записаны так, чтобы NaN тоже не прошёл */
    if (!(m->absorption[b] >= 0 && m->absorption[b] <= 1)) return 0;
    if (!(m->scattering[b] >= 0 && m->scattering[b] <= 1)) return 0;
    if (!(m->transmission[b] >= 0 && m->transmission[b] <= 1000)) return 0;
  }
  return 1;
}

void d3s_surface_init(d3s_surface *s, const d3s_material *m, int id) {
  int b;
  memset(s, 0, sizeof *s);
  s->material = id;
  for (b = 0; b < D3S_BANDS; b++) {
    double refl = D3S_MAX(0.002, 1.0 - m->absorption[b]);
    s->reflect[b] = (float)refl;
    s->reflect_db[b] = (float)(-10.0 * log10(refl));
    s->scatter[b] = m->scattering[b];
    /* зеркально уходит нерассеянная доля; остальное подхватывает симуляция */
    s->mirror[b] = (float)sqrt(D3S_MAX(0.002, (1.0 - m->absorption[b]) * (1.0 - m->scattering[b])));
    s->through[b] = (float)d3s_db_amp(-m->transmission[b]);
  }
}
