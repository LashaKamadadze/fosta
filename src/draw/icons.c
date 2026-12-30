// The icon set: drawn on a 24 unit grid with one stroke, painted with a
// distance function, and fitted to the pixel grid so that small sizes are crisp.
#include "draw/cmd.h"
#include <math.h>

// ── The drawings ────────────────────────────────────────────────
// M L H V C Z as in SVG, always absolute. A radius large sweep x y: an arc.
// O x y r: circle. R x y w h r: rounded rectangle. D x y r: dot.
// P x y outer inner n: star. G x y outer inner n: cog wheel.
// F: what follows is filled as well. S x0 y0 x1 y1: a stroke with a gap around it.
static const char *const art[IC_COUNT] = {
    [IC_INBOX] = "M3.75 13.25L6.3 6.35A2 0 1 8.2 5H15.8A2 0 1 17.7 6.35L20.25 13.25V17A2 0 1 18.25 19H5.75A2 0 1 3.75 17ZM3.75 13.25H8.25L9.75 15.5H14.25L15.75 13.25H20.25",
    [IC_STAR] = "P12 12.75 9.1 4.1 5",
    [IC_STAR_FILL] = "FP12 12.75 9.1 4.1 5",
    [IC_SEND] = "M20.25 3.75L3.75 10.25L10.5 13.5L13.75 20.25ZM20.25 3.75L10.5 13.5",
    [IC_DRAFT] = "M4 20L4.9 15.7L15.4 5.2A2.4 0 1 18.8 8.6L8.3 19.1ZM13.4 7.2L16.8 10.6M14 20H20",
    [IC_ARCHIVE] = "R3.5 4.5 17 4.5 1.25M5.25 9V17.5A2 0 0 7.25 19.5H16.75A2 0 0 18.75 17.5V9M10 13H14",
    [IC_TRASH] = "M4.25 6.75H19.75M9 6.75V5.5A1.5 0 1 10.5 4H13.5A1.5 0 1 15 5.5V6.75M6.25 6.75L7 18.15A2 0 0 9 20H15A2 0 0 17 18.15L17.75 6.75M10.25 11V15.75M13.75 11V15.75",
    [IC_SPAM] = "M8.4 3.75H15.6L20.25 8.4V15.6L15.6 20.25H8.4L3.75 15.6V8.4ZM12 7.75V12.5D12 16 1.15",
    [IC_FOLDER] = "M3.5 7A2 0 1 5.5 5H9.1L11.4 7.5H18.5A2 0 1 20.5 9.5V17A2 0 1 18.5 19H5.5A2 0 1 3.5 17Z",
    [IC_FOLDER_OPEN] = "M3.5 17V7A2 0 1 5.5 5H9.1L11.4 7.5H16.5A2 0 1 18.5 9.5V11M3.5 17L5.9 12.2A2.2 0 1 7.9 11H20A1.2 0 1 21.1 12.7L18.8 17.8A2 0 1 17 19H5.5A2 0 1 3.5 17Z",
    [IC_LABEL] = "M4 5.75A1.75 0 1 5.75 4H11.2A2 0 1 12.6 4.6L19.7 11.7A2 0 1 19.7 14.5L14.5 19.7A2 0 1 11.7 19.7L4.6 12.6A2 0 1 4 11.2ZD8.4 8.4 1.3",
    [IC_CLOCK] = "O12 12 8.5M12 7.25V12L15.25 14",
    [IC_SNOOZE] = "O12 13 7.25M3.75 6.9L6.75 4.1M20.25 6.9L17.25 4.1M9.75 10.5H14.25L9.75 15.5H14.25",
    [IC_BELL] = "M4.5 17C5.9 15.4 6.25 13.7 6.25 10A5.75 0 1 17.75 10C17.75 13.7 18.1 15.4 19.5 17ZM9.9 20.1A2.7 0 0 14.1 20.1",
    [IC_BELL_OFF] = "M4.5 17C5.9 15.4 6.25 13.7 6.25 10A5.75 0 1 17.75 10C17.75 13.7 18.1 15.4 19.5 17ZM9.9 20.1A2.7 0 0 14.1 20.1S4 3.5 20 19.5",
    [IC_SEARCH] = "O10.75 10.75 6.5M15.5 15.5L20 20",
    [IC_COMPOSE] = "M11.5 5H6.5A2 0 0 4.5 7V17.5A2 0 0 6.5 19.5H17A2 0 0 19 17.5V12.5M9.25 14.75L9.9 11.5L17.4 4A1.8 0 1 20 6.6L12.5 14.1Z",
    [IC_REPLY] = "M9.25 5.5L3.75 11L9.25 16.5M3.75 11H14.25A6 0 1 20.25 17V18.75",
    [IC_REPLY_ALL] = "M7.25 6L2.5 11L7.25 16M12 6L7.25 11L12 16M7.25 11H15.25A6 0 1 21.25 17V18.75",
    [IC_FORWARD] = "M14.75 5.5L20.25 11L14.75 16.5M20.25 11H9.75A6 0 0 3.75 17V18.75",
    [IC_ATTACH] = "M19.2 11.2L11.9 18.5A4.7 0 1 5.25 11.85L12.55 4.55A3.13 0 1 16.98 8.98L9.78 16.18A1.56 0 1 7.57 13.97L14.1 7.45",
    [IC_DOWNLOAD] = "M12 4V15.25M7.25 10.5L12 15.25L16.75 10.5M4.5 19.5H19.5",
    [IC_UPLOAD] = "M12 15.25V4M7.25 8.75L12 4L16.75 8.75M4.5 19.5H19.5",
    [IC_CLOSE] = "M6 6L18 18M18 6L6 18",
    [IC_CHECK] = "M4.75 12.5L9.75 17.5L19.25 6.75",
    [IC_PLUS] = "M12 4.75V19.25M4.75 12H19.25",
    [IC_MINUS] = "M4.75 12H19.25",
    [IC_MORE] = "D5.25 12 1.6D12 12 1.6D18.75 12 1.6",
    [IC_CHEVRON_DOWN] = "M6.25 9.25L12 15L17.75 9.25",
    [IC_CHEVRON_RIGHT] = "M9.25 6.25L15 12L9.25 17.75",
    [IC_CHEVRON_LEFT] = "M14.75 6.25L9 12L14.75 17.75",
    [IC_CHEVRON_UP] = "M6.25 14.75L12 9L17.75 14.75",
    [IC_ARROW_LEFT] = "M4.25 12H19.75M10.5 5.75L4.25 12L10.5 18.25",
    [IC_ARROW_RIGHT] = "M4.25 12H19.75M13.5 5.75L19.75 12L13.5 18.25",
    [IC_ARROW_UP] = "M12 4.25V19.75M5.75 10.5L12 4.25L18.25 10.5",
    [IC_ARROW_DOWN] = "M12 4.25V19.75M5.75 13.5L12 19.75L18.25 13.5",
    [IC_SETTINGS] = "G12 12 9.3 7 8O12 12 2.6",
    [IC_CALENDAR] = "R4 5.25 16 14.75 2.25M4 10H20M8.25 3.25V6.75M15.75 3.25V6.75D15.9 15.4 1.35",
    [IC_CONTACTS] = "R5.75 3.75 14 16.5 2.25M3.25 8.25H5.75M3.25 12H5.75M3.25 15.75H5.75O12.75 9.6 2.3M8.9 16.2A4.2 0 1 16.6 16.2",
    [IC_PERSON] = "O12 8 3.9M4.75 19.75A7.4 0 1 19.25 19.75",
    [IC_PEOPLE] = "O9 8.5 3.5M2.75 19A6.45 0 1 15.25 19M15.4 5.2A3.5 0 1 15.4 11.8M18.1 13.9A6.45 0 1 21.25 19",
    [IC_FILTER] = "M4 5H20L14 12.4V17.6L10 19.75V12.4Z",
    [IC_SORT] = "M7.5 4.75V19.25M3.75 15.5L7.5 19.25L11.25 15.5M14 6H20.5M14 11H18.75M14 16H17",
    [IC_REFRESH] = "M19.3 8.75A8 1 0 19.7 14.2M19.5 4V8.75H14.75",
    [IC_UNDO] = "M8.5 4.75L4.25 9L8.5 13.25M4.25 9H14.5A5.25 0 1 14.5 19.5H9.5",
    [IC_REDO] = "M15.5 4.75L19.75 9L15.5 13.25M19.75 9H9.5A5.25 0 0 9.5 19.5H14.5",
    [IC_BOLD] = "M7.25 4.75H12.4A3.5 0 1 12.4 11.75H7.25ZM7.25 11.75H13.4A3.75 0 1 13.4 19.25H7.25Z",
    [IC_ITALIC] = "M10.25 4.75H17M7 19.25H13.75M13.9 4.75L10.1 19.25",
    [IC_UNDERLINE] = "M7 4.25V10.25A5 0 0 17 10.25V4.25M5.75 19.75H18.25",
    [IC_STRIKE] = "M16.4 7.4C15.8 5.6 14.2 4.6 12 4.6C9.4 4.6 7.6 5.9 7.6 8C7.6 9.5 8.3 10.6 9.6 11.4M15.7 13.9C16.3 14.5 16.6 15.2 16.6 16C16.6 18.1 14.8 19.4 12 19.4C9.6 19.4 7.9 18.4 7.3 16.6M4 12H20",
    [IC_LINK] = "M10.1 13.7A4.1 0 0 16 14L19 11A4.17 0 0 13.1 5.1L11.9 6.3M13.9 10.3A4.1 0 0 8 10L5 13A4.17 0 0 10.9 18.9L12.1 17.7",
    [IC_IMAGE] = "R3.75 4.75 16.5 14.5 2.25M4 16.6L8.6 12.4L12 15.6L15.6 11.6L20 15.8D8.6 8.9 1.35",
    [IC_LIST_BULLET] = "D5 6.25 1.35D5 12 1.35D5 17.75 1.35M9.75 6.25H20M9.75 12H20M9.75 17.75H20",
    [IC_LIST_NUMBER] = "M4 5.4L5.75 4.25V9.5M4.1 15.3A1.65 0 1 7.3 15.9C7.3 17.2 4.1 18.2 4.1 19.75H7.4M11.5 7H20M11.5 17H20",
    [IC_QUOTE] = "O7.4 14.6 2.75M4.65 14.6C4.65 10.8 6 8.2 8.9 6.75O16.6 14.6 2.75M13.85 14.6C13.85 10.8 15.2 8.2 18.1 6.75",
    [IC_CODE] = "M8 7L3 12L8 17M16 7L21 12L16 17M13.6 4.75L10.4 19.25",
    [IC_ALIGN_LEFT] = "M4 5.25H20M4 9.75H14M4 14.25H20M4 18.75H11.5",
    [IC_ALIGN_CENTER] = "M4 5.25H20M7 9.75H17M4 14.25H20M8.25 18.75H15.75",
    [IC_ALIGN_RIGHT] = "M4 5.25H20M10 9.75H20M4 14.25H20M12.5 18.75H20",
    [IC_TEXT_COLOR] = "M7 15L12 3.75L17 15M8.7 11.25H15.3FR5 18.75 14 1.5 .6",
    [IC_TEXT_SIZE] = "M2.75 18.75L8 5.25L13.25 18.75M4.6 14.1H11.4M14.5 18.75L17.9 10.5L21.3 18.75M15.6 16H20.2",
    [IC_TABLE] = "R3.75 4.75 16.5 14.5 2.25M3.75 9.6H20.25M3.75 14.4H20.25M12 9.6V19.25",
    [IC_EMOJI] = "O12 12 8.5D9 9.9 1.2D15 9.9 1.2M8.1 14A4.7 0 0 15.9 14",
    [IC_LOCK] = "R4.75 10.5 14.5 9.75 2.25M7.9 10.5V8A4.1 0 1 16.1 8V10.5M12 14.25V16.5",
    [IC_UNLOCK] = "R4.75 10.5 14.5 9.75 2.25M7.9 10.5V7.6A4.1 0 1 15.7 5.9M12 14.25V16.5",
    [IC_SHIELD] = "M12 3.5L19 6V11.5C19 16 16.25 19 12 20.75C7.75 19 5 16 5 11.5V6Z",
    [IC_SHIELD_CHECK] = "M12 3.5L19 6V11.5C19 16 16.25 19 12 20.75C7.75 19 5 16 5 11.5V6ZM8.6 11.9L11.1 14.4L15.5 9.5",
    [IC_WARNING] = "M10.25 4.75A2.05 0 1 13.75 4.75L20.75 16.75A2 0 1 19 19.75H5A2 0 1 3.25 16.75ZM12 9V12.75D12 16.1 1.15",
    [IC_INFO] = "O12 12 8.5M12 11.25V16.25D12 7.9 1.15",
    [IC_EYE] = "M2.5 12C4.6 8 7.9 5.75 12 5.75C16.1 5.75 19.4 8 21.5 12C19.4 16 16.1 18.25 12 18.25C7.9 18.25 4.6 16 2.5 12ZO12 12 2.9",
    [IC_EYE_OFF] = "M2.5 12C4.6 8 7.9 5.75 12 5.75C16.1 5.75 19.4 8 21.5 12C19.4 16 16.1 18.25 12 18.25C7.9 18.25 4.6 16 2.5 12ZO12 12 2.9S4.5 4.5 19.5 19.5",
    [IC_PRINT] = "M7 8.5V4H17V8.5M7 16.75H5.75A2 0 1 3.75 14.75V10.5A2 0 1 5.75 8.5H18.25A2 0 1 20.25 10.5V14.75A2 0 1 18.25 16.75H17M7 13.75H17V20H7Z",
    [IC_COPY] = "R8.5 8.5 11.75 11.75 2.25M5.75 15.5A2 0 1 3.75 13.5V6A2.25 0 1 6 3.75H13.5A2 0 1 15.5 5.75",
    [IC_CUT] = "O6.75 17.25 2.6O17.25 17.25 2.6M8.4 15.2L17 3.75M15.6 15.2L7 3.75",
    [IC_PASTE] = "M8.75 5H7A2 0 0 5 7V18.25A2 0 0 7 20.25H17A2 0 0 19 18.25V7A2 0 0 17 5H15.25R8.75 3.5 6.5 3.25 1.1M9 11.25H15M9 15.25H13",
    [IC_EXTERNAL] = "M13.75 4.25H19.75V10.25M19.75 4.25L11.25 12.75M17.75 14V17.5A2 0 1 15.75 19.5H6.5A2 0 1 4.5 17.5V8.25A2 0 1 6.5 6.25H10",
    [IC_EXPAND] = "M14 4.25H19.75V10M19.75 4.25L13.75 10.25M10 19.75H4.25V14M4.25 19.75L10.25 13.75",
    [IC_COLLAPSE] = "M14 4.5V10H19.5M14 10L20.25 3.75M10 19.5V14H4.5M10 14L3.75 20.25",
    [IC_PIN] = "M8 4H16M9.25 4V9.5L6.25 12.5V14.75H17.75V12.5L14.75 9.5V4M12 14.75V20.5",
    [IC_PIN_FILL] = "M8 4H16M12 14.75V20.5FM9.25 4V9.5L6.25 12.5V14.75H17.75V12.5L14.75 9.5V4Z",
    [IC_MUTE] = "M3.75 9.25H7L11.5 5.25V18.75L7 14.75H3.75ZM15.5 9.6L20.25 14.4M20.25 9.6L15.5 14.4",
    [IC_BLOCK] = "O12 12 8.5M6 6L18 18",
    [IC_UNSUBSCRIBE] = "M20.25 11V7.25A2 0 0 18.25 5.25H5.75A2 0 0 3.75 7.25V16.75A2 0 0 5.75 18.75H12M4.3 6.9L12 12.75L19.7 6.9M15.75 15.25L20.5 20M20.5 15.25L15.75 20",
    [IC_READ] = "M3.75 9.9L11 4.5A1.7 0 1 13 4.5L20.25 9.9V17.75A2 0 1 18.25 19.75H5.75A2 0 1 3.75 17.75ZM4 10.2L12 15.25L20 10.2",
    [IC_UNREAD] = "M13 5.25H5.75A2 0 0 3.75 7.25V16.75A2 0 0 5.75 18.75H18.25A2 0 0 20.25 16.75V11M4.3 6.9L12 12.75L15.25 10.4D18.9 5.9 2.5",
    [IC_SUN] = "O12 12 3.9M12 3V4.75M12 19.25V21M3 12H4.75M19.25 12H21M5.6 5.6L6.9 6.9M17.1 17.1L18.4 18.4M18.4 5.6L17.1 6.9M6.9 17.1L5.6 18.4",
    [IC_MOON] = "M20 14.3A8.25 1 1 9.7 4A6.6 0 0 20 14.3Z",
    [IC_KEYBOARD] = "R2.75 6 18.5 12 2.25D6.75 10 1D10.25 10 1D13.75 10 1D17.25 10 1M8.25 14.25H15.75",
    [IC_GLOBE] = "O12 12 8.5M3.5 12H20.5M12 3.5C14.6 6 15.9 9 15.9 12C15.9 15 14.6 18 12 20.5C9.4 18 8.1 15 8.1 12C8.1 9 9.4 6 12 3.5Z",
    [IC_LOCATION] = "M12 20.75C8 17 5.25 13.8 5.25 10.25A6.75 0 1 18.75 10.25C18.75 13.8 16 17 12 20.75ZO12 10.25 2.4",
    [IC_VIDEO] = "R2.75 6.25 12.75 11.5 2.25M15.5 10.75L21.25 7.75V16.25L15.5 13.25",
    [IC_REPEAT] = "M4.5 11.25V10A3.25 0 1 7.75 6.75H19.25M16.25 3.75L19.25 6.75L16.25 9.75M19.5 12.75V14A3.25 0 1 16.25 17.25H4.75M7.75 14.25L4.75 17.25L7.75 20.25",
#define PAGE "M13.5 3.75H7.25A2 0 0 5.25 5.75V18.25A2 0 0 7.25 20.25H16.75A2 0 0 18.75 18.25V9ZM13.5 3.75V9H18.75"
    [IC_FILE] = PAGE,
    [IC_FILE_TEXT] = PAGE "M8.75 12.75H15.25M8.75 16.25H13",
    [IC_FILE_IMAGE] = PAGE "FM8.4 16.75L10.9 13L12.6 15.2L13.6 14.1L15.6 16.75Z",
    [IC_FILE_PDF] = PAGE "M8.75 17C10.75 15.9 11.9 13.7 11.9 11.75C11.9 13.7 13.2 15.4 15.25 15.5C13.2 15.3 10.6 15.9 8.75 17Z",
    [IC_FILE_ZIP] = PAGE "M9.5 6.9V7M9.5 9.9V10M9.5 13V15.75",
    [IC_FILE_AUDIO] = PAGE "O10.1 15.9 1.4M11.5 15.9V11.75L14.6 12.9",
    [IC_FILE_VIDEO] = PAGE "FM10.4 12.4L14.6 14.75L10.4 17.1Z",
    [IC_FILE_SHEET] = PAGE "M8.4 12.25H15.6V16.9H8.4ZM12 12.25V16.9",
    [IC_FILE_CODE] = PAGE "M10.1 12.25L8 14.4L10.1 16.55M13.9 12.25L16 14.4L13.9 16.55",
    [IC_CLOUD] = "M7.25 18.75A4.4 0 1 6.6 10A5.7 0 1 17.5 9.75A4.55 0 1 17 18.75Z",
    [IC_CLOUD_OFF] = "M7.25 18.75A4.4 0 1 6.6 10A5.7 0 1 17.5 9.75A4.55 0 1 17 18.75ZS4.5 4.5 20 20",
    [IC_KEY] = "O7.9 16.1 4.1M10.8 13.2L20 4M15.5 8.5L18.5 11.5",
    [IC_SIGNATURE] = "M3.5 15.25C7.5 12.5 10 4.25 7.6 4.25C5.2 4.25 6.6 15.25 9.4 15.25C11.6 15.25 11.4 10.5 12.9 10.5C14.2 10.5 13.3 14.5 15 14.5C16.4 14.5 16.6 12.75 20.5 12.75M4 19.75H20",
    [IC_TEMPLATE] = "R3.75 4 16.5 16 2.25M3.75 9.25H20.25M10 9.25V20",
    [IC_RULES] = "M3.75 7L5.5 8.75L8.75 5M12 7H20.25M3.75 16.75L5.5 18.5L8.75 14.75M12 16.75H20.25",
    [IC_SPLIT] = "R3.75 4.75 16.5 14.5 2.25M12 4.75V19.25",
    [IC_WINDOW] = "R3.75 4.75 16.5 14.5 2.25M3.75 9.25H20.25",
    [IC_DRAG] = "D9 6 1.4D15 6 1.4D9 12 1.4D15 12 1.4D9 18 1.4D15 18 1.4",
    [IC_PALETTE] = "M12 3.5A8.5 0 0 12 20.5C13.7 20.5 14.2 19.3 13.6 18.1C12.9 16.7 13.8 15.25 15.3 15.25H17.25A3.25 0 0 20.5 12A8.5 0 0 12 3.5ZD7.75 12.75 1.2D9.6 8.4 1.2D14.4 8.4 1.2",
    [IC_TRANSLATE] = "M3.25 6.5H12.75M8 4.25V6.5M11 6.5C10.2 10 7.5 12.75 3.9 14M5.3 9.25C6.3 11.2 7.9 12.7 10 13.6M12 19.75L16.4 9.75L20.75 19.75M13.4 16.5H19.4",
    [IC_SPARK] = "M12 3.5C12.7 9 15 11.3 20.5 12C15 12.7 12.7 15 12 20.5C11.3 15 9 12.7 3.5 12C9 11.3 11.3 9 12 3.5Z",
    [IC_COMMAND] = "M9.25 6.6V17.4A2.65 1 1 6.6 14.75H17.4A2.65 1 1 14.75 17.4V6.6A2.65 1 1 17.4 9.25H6.6A2.65 1 1 9.25 6.6Z",
    [IC_LOGOUT] = "M10 4.25H6.5A2 0 0 4.5 6.25V17.75A2 0 0 6.5 19.75H10M15.5 7.75L19.75 12L15.5 16.25M9.5 12H19.75",
};
#undef PAGE

// ── From drawing to line segments ───────────────────────────────
typedef struct { float x0, y0, x1, y1; } Seg;
typedef struct { int first, n; bool fill, gap; } Layer; // layers are painted in turn
typedef struct {
    Vec(Seg) seg;
    Layer layer[16];
    int nlayer;
    float ax[32], ay[32]; // where upright and level strokes lie, for fitting
    int nx, ny;
    float x, y, sx, sy;
} Pen;

static void anchor(float *a, int *n, float v) {
    for (int i = 0; i < *n; i++) if (fabsf(a[i] - v) < 0.3f) return;
    if (*n < 32) a[(*n)++] = v;
}
static void line_to(Pen *p, float x, float y) {
    if (p->x == x && fabsf(p->y - y) > 2) anchor(p->ax, &p->nx, x);
    if (p->y == y && fabsf(p->x - x) > 2) anchor(p->ay, &p->ny, y);
    vec_push(&p->seg, ((Seg){p->x, p->y, x, y}));
    p->x = x; p->y = y;
}
static void curve_to(Pen *p, float x, float y) {
    vec_push(&p->seg, ((Seg){p->x, p->y, x, y}));
    p->x = x; p->y = y;
}
static void move_to(Pen *p, float x, float y) { p->x = p->sx = x; p->y = p->sy = y; }
static void arc(Pen *p, float cx, float cy, float r, float from, float to) {
    int n = MAX(4, (int)(fabsf(to - from) * sqrtf(r) * 4));
    for (int i = 1; i <= n; i++) {
        float a = from + (to - from) * (float)i / (float)n;
        curve_to(p, cx + r * cosf(a), cy + r * sinf(a));
    }
}
static void arc_to(Pen *p, float r, bool large, bool sweep, float x, float y) {
    float ddx = (x - p->x) / 2, ddy = (y - p->y) / 2, half = hypotf(ddx, ddy);
    r = MAX(r, half);
    float h = sqrtf(MAX(r * r - half * half, 0)) / half * (large == sweep ? -1 : 1);
    float cx = p->x + ddx - h * ddy, cy = p->y + ddy + h * ddx;
    float a = atan2f(p->y - cy, p->x - cx), b = atan2f(y - cy, x - cx), full = 2 * (float)M_PI;
    if (sweep && b < a) b += full;
    if (!sweep && b > a) b -= full;
    arc(p, cx, cy, r, a, b);
}
static void circle(Pen *p, float cx, float cy, float r) {
    if (r > 3) { anchor(p->ax, &p->nx, cx - r); anchor(p->ax, &p->nx, cx + r); anchor(p->ay, &p->ny, cy - r); anchor(p->ay, &p->ny, cy + r); }
    move_to(p, cx + r, cy);
    arc(p, cx, cy, r, 0, 2 * (float)M_PI);
}
static int numbers(const char **s, float *v, int max) {
    int n = 0;
    while (n < max) {
        while (**s == ' ') ++*s;
        if (!(**s == '-' || **s == '.' || (**s >= '0' && **s <= '9'))) break;
        char *end;
        v[n++] = strtof(*s, &end);
        *s = end;
    }
    return n;
}
static void layer(Pen *p, bool fill_, bool gap) {
    if (p->nlayer) p->layer[p->nlayer - 1].n = p->seg.n - p->layer[p->nlayer - 1].first;
    if (p->nlayer && !p->layer[p->nlayer - 1].n) p->nlayer--; // nothing in it
    if (p->nlayer < COUNT(p->layer)) p->layer[p->nlayer++] = (Layer){p->seg.n, 0, fill_, gap};
}
static void trace(Pen *p, const char *s) {
    layer(p, false, false);
    bool filled = false;
    while (*s) {
        char op = *s++;
        float v[6] = {0};
        numbers(&s, v, 6);
        switch (op) {
        case 'M': move_to(p, v[0], v[1]); break;
        case 'L': line_to(p, v[0], v[1]); break;
        case 'H': line_to(p, v[0], p->y); break;
        case 'V': line_to(p, p->x, v[0]); break;
        case 'Z': line_to(p, p->sx, p->sy); break;
        case 'A': arc_to(p, v[0], v[1] != 0, v[2] != 0, v[3], v[4]); break;
        case 'C': {
            float x0 = p->x, y0 = p->y;
            for (int i = 1; i <= 14; i++) {
                float t = (float)i / 14, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
                curve_to(p, a * x0 + b * v[0] + c * v[2] + d * v[4], a * y0 + b * v[1] + c * v[3] + d * v[5]);
            }
            break;
        }
        case 'O': circle(p, v[0], v[1], v[2]); break;
        case 'R': {
            float x = v[0], y = v[1], x1 = x + v[2], y1 = y + v[3], r = v[4];
            move_to(p, x + r, y);
            line_to(p, x1 - r, y); arc_to(p, r, false, true, x1, y + r);
            line_to(p, x1, y1 - r); arc_to(p, r, false, true, x1 - r, y1);
            line_to(p, x + r, y1); arc_to(p, r, false, true, x, y1 - r);
            line_to(p, x, y + r); arc_to(p, r, false, true, x + r, y);
            break;
        }
        case 'D': // a filled layer whose stroke makes up the rest of the radius
            layer(p, true, false);
            move_to(p, v[0] + 0.01f, v[1]);
            if (v[2] > 0.9f) move_to(p, v[0] + v[2] - 0.875f, v[1]), arc(p, v[0], v[1], v[2] - 0.875f, 0, 2 * (float)M_PI);
            else curve_to(p, v[0], v[1]);
            layer(p, filled, false);
            break;
        case 'P': case 'G': {
            int n = (int)v[4];
            float step = 2 * (float)M_PI / (float)n, up = -(float)M_PI / 2;
            for (int i = 0; i <= n; i++) {
                float a = up + step * (float)i;
                if (op == 'P') {
                    if (!i) move_to(p, v[0] + v[2] * cosf(a), v[1] + v[2] * sinf(a));
                    else curve_to(p, v[0] + v[2] * cosf(a), v[1] + v[2] * sinf(a));
                    if (i < n) curve_to(p, v[0] + v[3] * cosf(a + step / 2), v[1] + v[3] * sinf(a + step / 2));
                    continue;
                }
                static const float at_[4] = {-0.27f, -0.17f, 0.17f, 0.27f}; // foot, tip, tip, foot of a tooth, in steps
                for (int k = 0; k < 4 && (i < n || !k); k++) {
                    float b = a + at_[k] * step, r = k == 0 || k == 3 ? v[3] : v[2];
                    if (!i && !k) move_to(p, v[0] + r * cosf(b), v[1] + r * sinf(b));
                    else curve_to(p, v[0] + r * cosf(b), v[1] + r * sinf(b));
                }
            }
            break;
        }
        case 'F': filled = true; layer(p, true, false); break;
        case 'S':
            layer(p, false, true);
            move_to(p, v[0], v[1]);
            curve_to(p, v[2], v[3]);
            layer(p, filled, false);
            break;
        }
    }
    p->layer[p->nlayer - 1].n = p->seg.n - p->layer[p->nlayer - 1].first;
}

// ── Fitting: outer edges of straight strokes go to whole pixels ─
static void fit(float *a, int n, float scale, float size, float stroke, float *to) {
    for (int i = 1; i < n; i++) // sorted, few
        for (int k = i; k > 0 && a[k - 1] > a[k]; k--) { float t = a[k]; a[k] = a[k - 1]; a[k - 1] = t; }
    // A stroke down the middle covers whole pixels only if the icon moves by half of one, all together
    float mid = size / 2;
    for (int i = 0; i < n; i++) if (fabsf(a[i] - 12) < 0.3f && (((int)size ^ (int)roundf(stroke)) & 1)) { mid -= 0.5f; break; }
    float odd = mid - floorf(mid);
    for (int i = 0; i < n; i++) {
        float side = a[i] < 12 ? -1 : 1, off = fabsf(a[i] - 12);
        if (off < 0.6f) { to[i] = mid + (a[i] - 12) * scale; continue; }
        float edge = off * scale + stroke / 2; // measured from the middle, so both sides stay alike
        to[i] = mid + side * (roundf(edge - odd) + odd - stroke / 2);
    }
    for (int i = 1; i < n; i++) if (to[i] < to[i - 1] + (a[i] - a[i - 1]) * scale * 0.5f) to[i] = to[i - 1] + (a[i] - a[i - 1]) * scale; // never on top of each other
}
static float fitted(const float *a, const float *to, int n, float scale, float v) {
    if (!n) return v * scale;
    if (v <= a[0]) return to[0] + (v - a[0]) * scale;
    if (v >= a[n - 1]) return to[n - 1] + (v - a[n - 1]) * scale;
    int i = 1;
    while (v > a[i]) i++;
    return to[i - 1] + (v - a[i - 1]) * (to[i] - to[i - 1]) / (a[i] - a[i - 1]);
}

// ── Painting ────────────────────────────────────────────────────
// Adds one layer to a mask. Row by row and stroke by stroke, so that the inner loop has nothing to decide
WIDE static void paint_layer(Mask *m, const Seg *s, int n, float hw, bool fill_, bool gap, float clear) {
    int w = m->w;
    float *near = xmalloc((size_t)w * (sizeof(float) + 1));
    u8 *in = (u8 *)(near + w);
    for (int y = 0; y < m->h; y++) {
        float py = (float)y + 0.5f;
        for (int x = 0; x < w; x++) near[x] = 1e9f, in[x] = 0;
        for (int i = 0; i < n; i++) {
            float x0 = s[i].x0, vx = s[i].x1 - x0, vy = s[i].y1 - s[i].y0, ay = py - s[i].y0, len = vx * vx + vy * vy, up = ay * vy;
            float by = len > 0 ? len : 1, on = len > 0 ? 1 : 0;
            for (int x = 0; x < w; x++) {
                float ax = (float)x + 0.5f - x0, t = (ax * vx + up) * on / by;
                t = t < 0 ? 0 : t;
                t = t > 1 ? 1 : t;
                float ex = ax - t * vx, ey = ay - t * vy, d = ex * ex + ey * ey;
                near[x] = d < near[x] ? d : near[x];
            }
            if (!fill_ || (s[i].y0 > py) == (s[i].y1 > py)) continue;
            float cross = x0 + ay * vx / vy;
            for (int x = 0; x < w; x++) in[x] ^= (float)x + 0.5f < cross;
        }
        u8 *o = &m->a[y * m->w];
        for (int x = 0; x < w; x++) {
            float d = sqrtf(near[x]);
            if (gap) o[x] = (u8)((float)o[x] * CLAMP(d - clear + 0.5f, 0, 1) + 0.5f);
            float c = in[x] ? 1 : CLAMP(MIN(d + 0.5f, hw) - MAX(d - 0.5f, -hw), 0, 1);
            o[x] = (u8)MAX(o[x], (int)(c * 255 + 0.5f));
        }
    }
    free(near);
}
// Masks that were asked for in this frame; the worker threads fill them
typedef struct { Mask *m; Pen p; float scale, stroke; } Fresh;
static Vec(Fresh) fresh;
static void fresh_job(void *ctx UNUSED, int i) {
    const Fresh *f = &fresh.v[i];
    for (int k = 0; k < f->p.nlayer; k++)
        if (f->p.layer[k].n) paint_layer(f->m, f->p.seg.v + f->p.layer[k].first, f->p.layer[k].n, f->stroke / 2, f->p.layer[k].fill, f->p.layer[k].gap,
                                         f->stroke * 0.5f + MAX(1.6f * f->scale, 1));
}
void icons_paint(void) {
    if (!fresh.n) return;
    pool_run(fresh_job, NULL, fresh.n, fresh.n > 2);
    for (int i = 0; i < fresh.n; i++) vec_free(&fresh.v[i].p.seg);
    fresh.n = 0;
}

typedef struct { u32 key, used; Mask *m; } Slot;
static Vec(Slot) slots;
static u32 frame_no;

const Mask *icon_mask(Icon ic, float size, int phase_x, int phase_y) {
    u32 key = (u32)ic << 16 | (u32)(size * 4) << 4 | (u32)(phase_x & 3) << 2 | (u32)(phase_y & 3);
    int lo = 0, hi = slots.n;
    while (lo < hi) { int k = (lo + hi) / 2; if (slots.v[k].key < key) lo = k + 1; else hi = k; }
    if (lo < slots.n && slots.v[lo].key == key) { slots.v[lo].used = frame_no; return slots.v[lo].m; }
    Mask *m = xcalloc(1, sizeof *m);
    bool whole = size == floorf(size) && !phase_x && !phase_y;
    m->w = m->h = (int)ceilf(size) + (whole ? 0 : 1);
    m->a = xcalloc((size_t)(m->w * m->h), 1);
    float scale = size / 24, stroke = MAX(1.75f * scale, 1), tx[32], ty[32];
    Pen p = {0};
    if (art[ic]) trace(&p, art[ic]);
    if (!whole) p.nx = p.ny = 0;
    fit(p.ax, p.nx, scale, size, stroke, tx);
    fit(p.ay, p.ny, scale, size, stroke, ty);
    for (int i = 0; i < p.seg.n; i++) {
        Seg *s = &p.seg.v[i];
        s->x0 = fitted(p.ax, tx, p.nx, scale, s->x0) + (float)phase_x / 4;
        s->x1 = fitted(p.ax, tx, p.nx, scale, s->x1) + (float)phase_x / 4;
        s->y0 = fitted(p.ay, ty, p.ny, scale, s->y0) + (float)phase_y / 4;
        s->y1 = fitted(p.ay, ty, p.ny, scale, s->y1) + (float)phase_y / 4;
    }
    vec_push(&fresh, ((Fresh){m, p, scale, stroke}));
    vec_room(&slots, 1);
    memmove(slots.v + lo + 1, slots.v + lo, (size_t)(slots.n - lo) * sizeof *slots.v);
    slots.v[lo] = (Slot){key, frame_no, m};
    slots.n++;
    return m;
}
static void drop(bool all) {
    int n = 0;
    for (int i = 0; i < slots.n; i++) {
        if (all || frame_no - slots.v[i].used > 600) free(slots.v[i].m->a), free(slots.v[i].m);
        else slots.v[n++] = slots.v[i];
    }
    slots.n = n;
    if (all) vec_free(&slots), vec_free(&fresh);
}
void icon_gc(void) {
    frame_no++;
    if (slots.n > 400) drop(false); // many sizes were in use, for an animation
}
void icon_free_all(void) { drop(true); }
