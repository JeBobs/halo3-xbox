/* camo_check.c: the part of the picture that is copied for active camouflage (xr_game.c), against the cloaked spheres'
own points: run.sh. */
void nx_gpu_show_frames(void);
#include "../xr_game.c"

static struct xr_viewport window;
static long copied[4];
static struct xr_texture picture = { .width = 320, .height = 240 };
static unsigned long cache = 512 * 1024, frame = 10, copies;

const struct xr_viewport *xr_viewport(void) { return &window; }
unsigned long xr_screen_width(void) { return 640; }
unsigned long xr_screen_height(void) { return 480; }
unsigned long xr_texture_cache_bytes(void) { return cache; }
unsigned long xr_texture_cache_busy(void) { return 0; }
unsigned long xr_frame_count(void) { return frame; }
int xr_mesh_draw(const struct xr_mesh *mesh) { return mesh->camo != NULL; }
unsigned long xr_texture_width(const struct xr_texture *t) { return t->width; }
unsigned long xr_texture_height(const struct xr_texture *t) { return t->height; }
void xr_log(const char *format, ...) { (void)format; }
void xr_copy_picture(struct xr_texture *to, const struct xr_texture *from, const long part[4]) { (void)to; (void)from; copies++; memcpy(copied, part, sizeof(copied)); }
struct xr_texture *xr_texture_create_evictable(unsigned long width, unsigned long height, unsigned long levels, int format,
	struct xr_texture **owner)
{
	(void)levels, (void)format, (void)owner;
	picture.width = (unsigned short)width;
	picture.height = (unsigned short)height;
	return &picture;
}

static float some(float low, float high) { return low + (high - low) * (float)rand() / (float)RAND_MAX; }

int main(void)
{
	/* (an eye at the origin that looks along x, y to its left, z up) */
	const float m[16] = { 0, -1.2f, 0, 0, 0, 0, 1.6f, 0, 0, 0, 0, 0.01f, 1, 0, 0, 0 };
	struct xr_game_mesh source;
	struct xr_mesh mesh;
	unsigned long turn, outside = 0, wrong = 0, sharp = 0;

	for (turn = 0; turn < 20000; turn++)
	{
		const int count = 1 + rand() % 3, quarter = rand() % 4 == 0;
		float spheres[3][4], least = 1.0f;
		int k, point, axis;

		if (turn % 1000 == 0)
			camo.picture = NULL, cache = turn / 1000 % 2 ? 1536 * 1024 : 512 * 1024;
		window.left = quarter ? 320 : 0, window.top = quarter ? 240 : 0, window.right = 640, window.bottom = 480;
		camo.objects = 0;
		for (k = 0; k < count; k++)
		{
			spheres[k][0] = some(-2, 40), spheres[k][1] = some(-20, 20), spheres[k][2] = some(-10, 10), spheres[k][3] = some(0.2f, 2);
			xr_game_camo_object(spheres[k], 0);
		}
		camo_copy(m);
		if (copied[0] < window.left || copied[1] < window.top || copied[2] > window.right || copied[3] > window.bottom ||
			copied[2] <= copied[0] || copied[3] <= copied[1])
			wrong++;
		for (axis = 0; axis < 2; axis++)
		{
			const long side = axis ? picture.height : picture.width;

			if (camo.setup.corner[axis] != (float)copied[axis] ||
				fabs((float)(copied[2 + axis] - copied[axis]) * camo.setup.scale[axis] - (float)side) > 0.01f)
				wrong++;
			if (camo.setup.scale[axis] < least)
				least = camo.setup.scale[axis];
		}
		if (least < (cache > 1024 * 1024 ? 1.0f : 0.5f) - 1e-4f)
			wrong++;
		sharp += least >= 1.0f;
		for (point = 0; point < 200; point++)
		{
			const float *s = spheres[point % count];
			float n[3], at[3], length = 0, w, x, y;

			for (k = 0; k < 3; k++)
				n[k] = some(-1, 1), length += n[k] * n[k];
			for (k = 0; k < 3; k++)
				at[k] = s[k] + s[3] * n[k] / (float)sqrt(length);
			w = at[0];
			if (w < 0.1f)
				continue;
			/* (where the surface is, and where its shift reads) */
			x = (float)window.left + (0.5f + 0.5f * -1.2f * at[1] / w) * (float)(window.right - window.left);
			y = (float)window.top + (0.5f - 0.5f * 1.6f * at[2] / w) * (float)(window.bottom - window.top);
			if (x < (float)window.left || x > (float)window.right || y < (float)window.top || y > (float)window.bottom)
				continue;
			if (x < (float)copied[0] || x > (float)copied[2] || y < (float)copied[1] || y > (float)copied[3])
				outside++;
		}
	}
	/* the player's own arms: all of the view; from the frame after on one copy a frame, of all of it, for them and for what
	else is cloaked; and parts again once they are not */
	memset(&source, 0, sizeof(source));
	memset(&mesh, 0, sizeof(mesh));
	mesh.view_projection = m;
	source.camo = 1.0f;
	window.left = window.top = 0;
	copies = camo.objects = 0;
	camo.picture = NULL, cache = 512 * 1024;
	for (; frame < 15; frame++)
	{
		const float far_away[4] = { 30, 3, 0, 1 };

		xr_game_camo_object(far_away, 0);
		draw_camo(&source, &mesh);
		draw_camo(&source, &mesh);
		if (frame < 12)
		{
			xr_game_camo_object(far_away, 1);
			draw_camo(&source, &mesh);
		}
		if ((frame < 13) != (copied[0] == 0 && copied[1] == 0 && copied[2] == 640 && copied[3] == 480))
			wrong++;
	}
	if (copies != 6)
		wrong++;
	printf("camouflage's copy: 20000 views, %lu points outside it, %lu wrong, %lu in the screen's own pixels\n", outside, wrong, sharp);
	return outside || wrong;
}
